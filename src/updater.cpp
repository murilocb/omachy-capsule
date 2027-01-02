#include "updater.hpp"
#include "extract.hpp"
#include "icon.hpp"
#include "install.hpp"
#include "net.hpp"
#include "procs.hpp"
#include "zsync.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace capsule {

namespace {

constexpr size_t kMaxConcurrency = 8;
constexpr size_t kMaxNotesBytes = 4096;

struct ResolvedRelease {
  std::string version;
  std::string asset_name;
  std::string download_url;
  std::optional<uint64_t> size;
  std::optional<std::string> digest;
  std::string verification = "none";
  std::optional<std::string> etag;
  std::optional<std::string> notes;
  std::optional<std::string> page_url;
};

bool is_valid_sha256_hex(std::string_view s) {
  if (s.size() != 64) return false;
  return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

bool is_valid_sha512_hex(std::string_view s) {
  if (s.size() != 128) return false;
  return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

std::optional<std::string> sanitize_release_notes(std::optional<std::string> raw) {
  if (!raw) return std::nullopt;
  std::string out;
  out.reserve(std::min<size_t>(raw->size(), kMaxNotesBytes));
  bool truncated = false;
  for (size_t i = 0; i < raw->size(); ++i) {
    unsigned char ch = static_cast<unsigned char>((*raw)[i]);
    if (ch == '\r') continue;
    if (ch < 0x20 && ch != '\n' && ch != '\t') continue;
    if (out.size() >= kMaxNotesBytes) {
      truncated = true;
      break;
    }
    out.push_back(static_cast<char>(ch));
  }
  if (truncated) {
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0u) == 0x80u) {
      out.pop_back();
    }
    if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80u) != 0u) {
      out.pop_back();
    }
  }
  out = trim_ascii(out);
  if (out.empty()) return std::nullopt;
  return out;
}

std::optional<std::string> base64_to_sha512_hex(std::string_view b64) {
  std::string clean = trim_ascii(b64);
  if (clean.empty() || (clean.size() % 4) != 0) return std::nullopt;
  static constexpr std::array<int8_t, 128> kMap = []() {
    std::array<int8_t, 128> t{};
    t.fill(-1);
    for (int i = 'A'; i <= 'Z'; ++i) t[static_cast<size_t>(i)] = static_cast<int8_t>(i - 'A');
    for (int i = 'a'; i <= 'z'; ++i) t[static_cast<size_t>(i)] = static_cast<int8_t>(26 + i - 'a');
    for (int i = '0'; i <= '9'; ++i) t[static_cast<size_t>(i)] = static_cast<int8_t>(52 + i - '0');
    t['+'] = 62;
    t['/'] = 63;
    return t;
  }();

  std::vector<uint8_t> bytes;
  bytes.reserve((clean.size() / 4) * 3);
  for (size_t i = 0; i < clean.size(); i += 4) {
    uint32_t acc = 0;
    int pad = 0;
    for (size_t j = 0; j < 4; ++j) {
      unsigned char c = static_cast<unsigned char>(clean[i + j]);
      if (c == '=') {
        if (i + 4 != clean.size() || j < 2) return std::nullopt;
        ++pad;
        acc <<= 6;
      } else {
        if (pad > 0 || c >= 128 || kMap[c] < 0) return std::nullopt;
        acc = (acc << 6) | static_cast<uint32_t>(kMap[c]);
      }
    }
    bytes.push_back(static_cast<uint8_t>((acc >> 16) & 0xFFu));
    if (pad < 2) bytes.push_back(static_cast<uint8_t>((acc >> 8) & 0xFFu));
    if (pad < 1) bytes.push_back(static_cast<uint8_t>(acc & 0xFFu));
  }
  if (bytes.size() != 64) return std::nullopt;
  return hex_encode(bytes);
}

std::string strip_yaml_quotes(std::string_view raw) {
  std::string val = trim_ascii(raw);
  if (val.size() >= 2 && ((val.front() == '\'' && val.back() == '\'') ||
                          (val.front() == '"' && val.back() == '"'))) {
    return val.substr(1, val.size() - 2);
  }
  return val;
}

bool matches_arch(std::string_view low, AppImageArch arch) {
  switch (arch) {
    case AppImageArch::X86_64:
      return low.find("x86_64") != std::string_view::npos ||
             low.find("amd64") != std::string_view::npos ||
             low.find("x64") != std::string_view::npos;
    case AppImageArch::Aarch64:
      return low.find("aarch64") != std::string_view::npos ||
             low.find("arm64") != std::string_view::npos;
    case AppImageArch::X86:
      return low.find("i386") != std::string_view::npos ||
             low.find("i686") != std::string_view::npos;
    case AppImageArch::Arm:
      return low.find("armv7") != std::string_view::npos ||
             low.find("armhf") != std::string_view::npos;
    case AppImageArch::Riscv64:
      return low.find("riscv64") != std::string_view::npos;
    case AppImageArch::Unknown:
      return false;
  }
  return false;
}

bool is_incompatible_arch(std::string_view low, AppImageArch arch) {
  bool x64 = low.find("x86_64") != std::string_view::npos ||
             low.find("amd64") != std::string_view::npos ||
             low.find("x64") != std::string_view::npos;
  bool arm64 = low.find("aarch64") != std::string_view::npos ||
               low.find("arm64") != std::string_view::npos;
  bool armv7 = low.find("armv7") != std::string_view::npos ||
               low.find("armhf") != std::string_view::npos;
  bool x86 = low.find("i386") != std::string_view::npos ||
             low.find("i686") != std::string_view::npos;

  if (arch == AppImageArch::X86_64) return (arm64 || armv7 || x86) && !x64;
  if (arch == AppImageArch::Aarch64) return (x64 || armv7 || x86) && !arm64;
  return false;
}

struct GhLikeRelease {
  std::string tag_name;
  bool draft = false;
  bool prerelease = false;
  std::optional<std::string> published_at;
  std::optional<std::string> body;
  std::optional<std::string> html_url;
  std::vector<ReleaseAssetCandidate> assets;
};

std::vector<GhLikeRelease> parse_gh_releases(const Json& j) {
  std::vector<GhLikeRelease> out;
  auto parse_one = [](const Json& r) -> std::optional<GhLikeRelease> {
    auto tag = r.get_string("tag_name");
    if (!tag) return std::nullopt;
    GhLikeRelease rel;
    rel.tag_name = *tag;
    rel.draft = r.get_bool("draft").value_or(false);
    rel.prerelease = r.get_bool("prerelease").value_or(false);
    rel.published_at = r.get_string("published_at");
    rel.body = sanitize_release_notes(r.get_string("body"));
    if (auto u = r.get_string("html_url"); u && u->starts_with("https://")) rel.html_url = *u;
    if (const Json* arr = r.find("assets"); arr && arr->is_array()) {
      for (const auto& a : arr->as_array()) {
        auto name = a.get_string("name");
        auto url = a.get_string("browser_download_url");
        if (!name || !url) continue;
        ReleaseAssetCandidate c;
        c.name = *name;
        c.url = *url;
        if (auto sz = a.get_int("size"); sz && *sz >= 0) c.size = static_cast<uint64_t>(*sz);
        c.digest = a.get_string("digest");
        rel.assets.push_back(std::move(c));
      }
    }
    return rel;
  };

  if (j.is_array()) {
    for (const auto& item : j.as_array()) {
      if (auto r = parse_one(item)) out.push_back(std::move(*r));
    }
  } else if (j.is_object()) {
    if (auto r = parse_one(j)) out.push_back(std::move(*r));
  }
  return out;
}

std::vector<std::string_view> electron_yml_names_for_arch(AppImageArch arch) {
  std::vector<std::string_view> names;
  if (arch == AppImageArch::Aarch64) names.push_back("latest-linux-arm64.yml");
  else if (arch == AppImageArch::Arm) names.push_back("latest-linux-armv7l.yml");
  else if (arch == AppImageArch::X86) names.push_back("latest-linux-ia32.yml");
  names.push_back("latest-linux.yml");
  return names;
}

std::string normalize_asset_sep(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '%' && i + 2 < s.size() && s[i + 1] == '2' && s[i + 2] == '0') {
      out.push_back('-');
      i += 2;
    } else if (c == ' ' || c == '_' || c == '.') {
      out.push_back('-');
    } else {
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
  }
  return out;
}

std::string url_host_lower(std::string_view url) {
  std::string s = trim_ascii(url);
  size_t scheme = s.find("://");
  if (scheme == std::string::npos) return {};
  std::string_view rest = std::string_view(s).substr(scheme + 3);
  size_t end = rest.find_first_of("/?#");
  std::string_view auth = (end == std::string_view::npos) ? rest : rest.substr(0, end);
  size_t at = auth.rfind('@');
  if (at != std::string_view::npos) auth = auth.substr(at + 1);
  if (!auth.empty() && auth.front() == '[') {
    size_t rb = auth.find(']');
    if (rb != std::string_view::npos) return to_lower_ascii(auth.substr(1, rb - 1));
  }
  size_t colon = auth.find(':');
  if (colon != std::string_view::npos) auth = auth.substr(0, colon);
  return to_lower_ascii(auth);
}

std::string strip_etag_quotes(std::string_view raw) {
  std::string ver = trim_ascii(raw);
  if (ver.size() >= 2 && (ver[0] == 'W' || ver[0] == 'w') && ver[1] == '/') {
    ver.erase(0, 2);
  }
  while (!ver.empty() && ver.front() == '"') ver.erase(ver.begin());
  while (!ver.empty() && ver.back() == '"') ver.pop_back();
  return ver;
}

bool url_path_ends_with_yml(std::string_view url) {
  size_t qf = url.find_first_of("?#");
  std::string_view path = (qf == std::string_view::npos) ? url : url.substr(0, qf);
  std::string low = to_lower_ascii(path);
  return low.ends_with(".yml") || low.ends_with(".yaml");
}

struct VerifiedDownload {
  std::string download_url;
  std::optional<std::string> digest;
  std::string verification = "none";
};

VerifiedDownload resolve_asset_verification(
    const HttpClient& client,
    const ReleaseAssetCandidate& chosen,
    const std::vector<ReleaseAssetCandidate>& all_assets,
    AppImageArch arch,
    std::optional<std::string_view> gitlab_token = std::nullopt,
    std::optional<std::string_view> gitlab_token_host = std::nullopt) {
  std::string chosen_low = to_lower_ascii(chosen.name);
  std::string zsync_name_low = chosen_low + ".zsync";

  auto find_sha256sums = [&]() -> std::optional<std::string> {
    std::vector<const ReleaseAssetCandidate*> sum_assets;
    for (const auto& a : all_assets) {
      std::string l = to_lower_ascii(a.name);
      if (l == chosen_low + ".sha256" || l == chosen_low + ".sha256sum") {
        sum_assets.insert(sum_assets.begin(), &a);
      } else if (l == "sha256sums" || l == "sha256sums.txt" || l.ends_with("sha256sums.txt")) {
        sum_assets.push_back(&a);
      }
    }
    size_t tried = 0;
    for (const auto* a : sum_assets) {
      if (tried++ >= 4) break;
      auto fetched = client.get_bytes(a->url, std::nullopt, std::nullopt, std::nullopt,
                                      512 * 1024, false, gitlab_token, gitlab_token_host);
      if (fetched && !fetched->not_modified) {
        std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
        if (auto found_sha = parse_sha256sums_for_file(sv, chosen.name); found_sha) {
          return "sha256:" + *found_sha;
        }
      }
    }
    return std::nullopt;
  };

  for (const auto& a : all_assets) {
    if (to_lower_ascii(a.name) == zsync_name_low) {
      std::optional<std::string> sha256_dig;
      if (chosen.digest && chosen.digest->starts_with("sha256:")) {
        std::string hex_sha = chosen.digest->substr(7);
        if (is_valid_sha256_hex(hex_sha)) sha256_dig = "sha256:" + to_lower_ascii(hex_sha);
      }
      if (!sha256_dig) sha256_dig = find_sha256sums();
      return VerifiedDownload{
          .download_url = a.url,
          .digest = sha256_dig,
          .verification = sha256_dig ? "zsync+sha256" : "zsync-sha1",
      };
    }
  }

  if (chosen.digest && chosen.digest->starts_with("sha256:")) {
    std::string hex_sha = chosen.digest->substr(7);
    if (is_valid_sha256_hex(hex_sha)) {
      return VerifiedDownload{
          .download_url = chosen.url,
          .digest = "sha256:" + to_lower_ascii(hex_sha),
          .verification = "sha256",
      };
    }
  }

  if (auto found_sha = find_sha256sums(); found_sha) {
    return VerifiedDownload{
        .download_url = chosen.url,
        .digest = std::move(*found_sha),
        .verification = "sha256sums",
    };
  }

  auto yml_names = electron_yml_names_for_arch(arch);
  std::vector<const ReleaseAssetCandidate*> yml_assets;
  for (std::string_view want : yml_names) {
    for (const auto& a : all_assets) {
      if (to_lower_ascii(a.name) == want) {
        yml_assets.push_back(&a);
        break;
      }
    }
  }
  std::string chosen_norm = normalize_asset_sep(chosen.name);
  for (const auto* ya : yml_assets) {
    auto fetched = client.get_bytes(ya->url, std::nullopt, std::nullopt, std::nullopt,
                                    256 * 1024, false, gitlab_token, gitlab_token_host);
    if (!fetched || fetched->not_modified) continue;
    std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
    auto parsed = parse_electron_latest_yml(sv, "https://example.invalid/", chosen.name, arch);
    if (!parsed) {
      parsed = parse_electron_latest_yml(sv, "https://example.invalid/", std::nullopt, arch);
    }
    if (parsed && parsed->sha512_hex && is_valid_sha512_hex(*parsed->sha512_hex)) {
      std::string parsed_low = to_lower_ascii(parsed->asset_name);
      if (parsed_low == chosen_low || normalize_asset_sep(parsed->asset_name) == chosen_norm) {
        return VerifiedDownload{
            .download_url = chosen.url,
            .digest = "sha512:" + to_lower_ascii(*parsed->sha512_hex),
            .verification = "sha512",
        };
      }
    }
  }

  return VerifiedDownload{.download_url = chosen.url, .digest = std::nullopt, .verification = "none"};
}

std::string infer_verification_badge(const ReleaseAssetCandidate& chosen,
                                     const std::vector<ReleaseAssetCandidate>& all_assets,
                                     AppImageArch arch) {
  std::string chosen_low = to_lower_ascii(chosen.name);
  std::string zsync_low = chosen_low + ".zsync";
  bool has_native_sha256 = chosen.digest && chosen.digest->starts_with("sha256:") &&
                           is_valid_sha256_hex(chosen.digest->substr(7));
  for (const auto& a : all_assets) {
    if (to_lower_ascii(a.name) == zsync_low) {
      return has_native_sha256 ? "zsync+sha256" : "zsync-sha1";
    }
  }
  if (has_native_sha256) return "sha256";
  for (const auto& a : all_assets) {
    std::string l = to_lower_ascii(a.name);
    if (l == chosen_low + ".sha256" || l == chosen_low + ".sha256sum" ||
        l == "sha256sums" || l == "sha256sums.txt" || l.ends_with("sha256sums.txt")) {
      return "sha256sums";
    }
  }
  auto yml_names = electron_yml_names_for_arch(arch);
  for (const auto& a : all_assets) {
    std::string l = to_lower_ascii(a.name);
    for (std::string_view want : yml_names) {
      if (l == want) return "sha512";
    }
  }
  return "none";
}

std::expected<std::optional<ResolvedRelease>, std::string> resolve_gh_like(
    const HttpClient& client,
    const std::vector<GhLikeRelease>& releases,
    const UpdateSource& src,
    AppImageArch arch,
    std::optional<std::string> etag) {
  std::optional<std::string_view> glob =
      (src.filename_glob && !trim_ascii(*src.filename_glob).empty())
          ? std::optional<std::string_view>(*src.filename_glob)
          : std::nullopt;

  for (const auto& rel : releases) {
    if (rel.draft) continue;
    if (rel.prerelease && !src.allow_prereleases) continue;
    if (src.tag_prefix && !src.tag_prefix->empty() && !rel.tag_name.starts_with(*src.tag_prefix)) {
      continue;
    }

    std::vector<ReleaseAssetCandidate> appimages;
    for (const auto& a : rel.assets) {
      if (to_lower_ascii(a.name).ends_with(".appimage")) appimages.push_back(a);
    }
    auto idx = pick_best_asset_index(appimages, glob, arch);
    if (!idx) continue;
    const auto& chosen = appimages[*idx];

    auto ver = resolve_asset_verification(client, chosen, rel.assets, arch);
    return ResolvedRelease{
        .version = rel.tag_name,
        .asset_name = chosen.name,
        .download_url = std::move(ver.download_url),
        .size = chosen.size,
        .digest = std::move(ver.digest),
        .verification = std::move(ver.verification),
        .etag = std::move(etag),
        .notes = rel.body,
        .page_url = rel.html_url,
    };
  }
  return std::unexpected("no matching AppImage asset found in releases");
}

std::expected<std::optional<ResolvedRelease>, std::string> resolve_github(
    const HttpClient& client,
    const UpdateSource& src,
    AppImageArch arch,
    std::optional<std::string_view> github_token) {
  if (!src.repo || !is_valid_repo_slug(*src.repo, false)) {
    return std::unexpected("invalid GitHub repository (expected owner/repo)");
  }
  constexpr size_t kGhPageSize = 50;
  constexpr int kGhMaxPages = 3;
  bool use_list = src.allow_prereleases || (src.tag_prefix && !src.tag_prefix->empty());
  bool bypass_etag = src.last_error && src.last_error->starts_with("no matching ");
  std::optional<std::string_view> send_etag =
      (src.etag && !bypass_etag) ? std::optional<std::string_view>(*src.etag) : std::nullopt;
  std::string api_url = use_list
                            ? ("https://api.github.com/repos/" + *src.repo + "/releases?per_page=50")
                            : ("https://api.github.com/repos/" + *src.repo + "/releases/latest");
  auto fetched = client.get_bytes(api_url,
                                  send_etag,
                                  github_token,
                                  "application/vnd.github+json",
                                  kMaxMetadataBytes);
  if (!fetched) return std::unexpected(fetched.error());
  if (fetched->not_modified) return std::nullopt;

  std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
  auto json = Json::parse(sv);
  if (!json) return std::unexpected("failed parsing GitHub JSON: " + json.error());
  std::optional<std::string> first_etag = fetched->etag;
  auto first_releases = parse_gh_releases(*json);
  auto res = resolve_gh_like(client, first_releases, src, arch, first_etag);
  if (res) return res;

  if (use_list) {
    if (first_releases.size() >= kGhPageSize) {
      for (int page = 2; page <= kGhMaxPages; ++page) {
        std::string page_url = "https://api.github.com/repos/" + *src.repo +
                               "/releases?per_page=50&page=" + std::to_string(page);
        auto pf = client.get_bytes(page_url,
                                   std::nullopt,
                                   github_token,
                                   "application/vnd.github+json",
                                   kMaxMetadataBytes);
        if (!pf || pf->not_modified) break;
        std::string_view psv(reinterpret_cast<const char*>(pf->body.data()), pf->body.size());
        auto pjson = Json::parse(psv);
        if (!pjson) break;
        auto prels = parse_gh_releases(*pjson);
        if (prels.empty()) break;
        auto pres = resolve_gh_like(client, prels, src, arch, first_etag);
        if (pres) return pres;
        if (prels.size() < kGhPageSize) break;
      }
    }
    return res;
  }

  // Some repositories publish a source-only / assetless latest release (or upload assets later).
  // Fall back to the recent releases list so we resolve the newest stable release with a matching AppImage.
  std::string list_url = "https://api.github.com/repos/" + *src.repo + "/releases?per_page=50";
  auto list_fetched = client.get_bytes(list_url,
                                       std::nullopt,
                                       github_token,
                                       "application/vnd.github+json",
                                       kMaxMetadataBytes);
  if (!list_fetched) return res;
  std::string_view lsv(reinterpret_cast<const char*>(list_fetched->body.data()), list_fetched->body.size());
  auto ljson = Json::parse(lsv);
  if (!ljson) return res;
  auto fallback = resolve_gh_like(client, parse_gh_releases(*ljson), src, arch, std::move(first_etag));
  if (fallback) return fallback;
  return res;
}

std::expected<std::optional<ResolvedRelease>, std::string> resolve_forgejo(
    const HttpClient& client, const UpdateSource& src, AppImageArch arch) {
  if (!src.repo || !is_valid_repo_slug(*src.repo, false)) {
    return std::unexpected("invalid Codeberg/Forgejo repository (expected owner/repo)");
  }
  std::string base = (src.url && !src.url->empty()) ? *src.url : "https://codeberg.org";
  while (!base.empty() && base.back() == '/') base.pop_back();
  std::string api_url = base + "/api/v1/repos/" + *src.repo + "/releases?limit=30";

  bool bypass_etag = src.last_error && src.last_error->starts_with("no matching ");
  std::optional<std::string_view> send_etag =
      (src.etag && !bypass_etag) ? std::optional<std::string_view>(*src.etag) : std::nullopt;
  auto fetched = client.get_bytes(api_url,
                                  send_etag,
                                  std::nullopt, std::nullopt, kMaxMetadataBytes);
  if (!fetched) return std::unexpected(fetched.error());
  if (fetched->not_modified) return std::nullopt;

  std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
  auto json = Json::parse(sv);
  if (!json) return std::unexpected("failed parsing Forgejo JSON: " + json.error());
  return resolve_gh_like(client, parse_gh_releases(*json), src, arch, std::move(fetched->etag));
}

std::expected<std::optional<ResolvedRelease>, std::string> resolve_gitlab(
    const HttpClient& client,
    const UpdateSource& src,
    AppImageArch arch,
    std::optional<std::string_view> gitlab_token) {
  if (!src.repo || !is_valid_repo_slug(*src.repo, true)) {
    return std::unexpected("invalid GitLab repository (expected group/project)");
  }
  std::string base = (src.url && !src.url->empty()) ? *src.url : "https://gitlab.com";
  while (!base.empty() && base.back() == '/') base.pop_back();
  std::string gl_host = url_host_lower(base);
  std::optional<std::string_view> scoped_gl_token =
      (gl_host == "gitlab.com") ? gitlab_token : std::nullopt;
  std::string encoded;
  for (char c : *src.repo) {
    if (c == '/') encoded += "%2F";
    else encoded.push_back(c);
  }
  std::string api_url = base + "/api/v4/projects/" + encoded + "/releases?per_page=30";

  bool bypass_etag = src.last_error && src.last_error->starts_with("no matching ");
  std::optional<std::string_view> send_etag =
      (src.etag && !bypass_etag) ? std::optional<std::string_view>(*src.etag) : std::nullopt;
  auto fetched = client.get_bytes(api_url,
                                  send_etag,
                                  std::nullopt, std::nullopt, kMaxMetadataBytes, false,
                                  scoped_gl_token, std::optional<std::string_view>("gitlab.com"));
  if (!fetched) return std::unexpected(fetched.error());
  if (fetched->not_modified) return std::nullopt;

  std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
  auto json = Json::parse(sv);
  if (!json || !json->is_array()) return std::unexpected("failed parsing GitLab JSON");

  std::optional<std::string_view> glob =
      (src.filename_glob && !trim_ascii(*src.filename_glob).empty())
          ? std::optional<std::string_view>(*src.filename_glob)
          : std::nullopt;

  for (const auto& rel : json->as_array()) {
    auto tag = rel.get_string("tag_name");
    if (!tag) continue;
    if (rel.get_bool("upcoming_release").value_or(false) && !src.allow_prereleases) continue;
    if (src.tag_prefix && !src.tag_prefix->empty() && !tag->starts_with(*src.tag_prefix)) continue;
    const Json* assets = rel.find("assets");
    const Json* links = (assets && assets->is_object()) ? assets->find("links") : nullptr;
    if (!links || !links->is_array()) continue;

    std::vector<ReleaseAssetCandidate> all_links;
    std::vector<ReleaseAssetCandidate> cands;
    for (const auto& l : links->as_array()) {
      auto name = l.get_string("name");
      auto direct = l.get_string("direct_asset_url");
      auto url = direct ? direct : l.get_string("url");
      if (!name || !url) continue;
      ReleaseAssetCandidate cand{.name = *name, .url = *url};
      all_links.push_back(cand);
      if (to_lower_ascii(*name).ends_with(".appimage") || to_lower_ascii(*url).ends_with(".appimage")) {
        cands.push_back(std::move(cand));
      }
    }
    if (auto idx = pick_best_asset_index(cands, glob, arch); idx) {
      std::optional<std::string> page_url;
      if (const Json* lks = rel.find("_links"); lks && lks->is_object()) {
        if (auto su = lks->get_string("self"); su && su->starts_with("https://")) page_url = *su;
      }
      auto ver = resolve_asset_verification(client, cands[*idx], all_links, arch,
                                            scoped_gl_token, std::optional<std::string_view>("gitlab.com"));
      return ResolvedRelease{
          .version = *tag,
          .asset_name = cands[*idx].name,
          .download_url = std::move(ver.download_url),
          .size = std::nullopt,
          .digest = std::move(ver.digest),
          .verification = std::move(ver.verification),
          .etag = std::move(fetched->etag),
          .notes = sanitize_release_notes(rel.get_string("description")),
          .page_url = std::move(page_url),
      };
    }
  }
  return std::unexpected("no matching AppImage asset found in GitLab releases");
}

std::expected<std::optional<ResolvedRelease>, std::string> resolve_electron_yml(
    const HttpClient& client, const UpdateSource& src, AppImageArch arch) {
  if (!src.url || src.url->empty()) return std::unexpected("electron-yml source missing URL");
  std::string base = trim_ascii(*src.url);
  std::vector<std::string> urls;
  if (url_path_ends_with_yml(base)) {
    urls.push_back(base);
  } else {
    while (!base.empty() && base.back() == '/') base.pop_back();
    for (std::string_view name : electron_yml_names_for_arch(arch)) {
      urls.push_back(base + "/" + std::string(name));
    }
  }

  std::optional<std::string_view> glob =
      (src.filename_glob && !trim_ascii(*src.filename_glob).empty())
          ? std::optional<std::string_view>(*src.filename_glob)
          : std::nullopt;
  std::optional<std::string_view> send_etag =
      (urls.size() == 1 && src.etag) ? std::optional<std::string_view>(*src.etag) : std::nullopt;

  std::string last_err = "failed fetching electron-builder manifest";
  for (size_t i = 0; i < urls.size(); ++i) {
    auto fetched = client.get_bytes(urls[i], send_etag,
                                    std::nullopt, std::nullopt, kMaxMetadataBytes);
    if (!fetched) {
      last_err = fetched.error();
      continue;
    }
    if (fetched->not_modified) return std::nullopt;
    std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
    auto parsed = parse_electron_latest_yml(sv, zsync_base_url(urls[i], fetched->final_url), glob, arch);
    if (!parsed) {
      last_err = parsed.error();
      continue;
    }
    return ResolvedRelease{
        .version = parsed->version,
        .asset_name = parsed->asset_name,
        .download_url = parsed->download_url,
        .size = parsed->size,
        .digest = parsed->sha512_hex ? std::optional<std::string>("sha512:" + *parsed->sha512_hex) : std::nullopt,
        .verification = parsed->sha512_hex ? "sha512" : "none",
        .etag = (urls.size() == 1) ? std::move(fetched->etag) : std::nullopt,
        .notes = parsed->release_notes,
        .page_url = std::nullopt,
    };
  }
  return std::unexpected(last_err);
}

std::expected<std::optional<ResolvedRelease>, std::string> resolve_zsync_src(
    const HttpClient& client, const UpdateSource& src) {
  if (!src.url || src.url->empty()) return std::unexpected("zsync source missing URL");
  std::optional<std::string_view> send_etag =
      src.etag ? std::optional<std::string_view>(*src.etag) : std::nullopt;
  auto fetched = client.get_bytes(*src.url,
                                  send_etag,
                                  std::nullopt, std::nullopt, kMaxMetadataBytes);
  if (!fetched) return std::unexpected(fetched.error());
  if (fetched->not_modified) return std::nullopt;

  auto ctrl = parse_zsync(fetched->body, zsync_base_url(*src.url, fetched->final_url));
  if (!ctrl) return std::unexpected(ctrl.error());
  return ResolvedRelease{
      .version = "zsync-" + ctrl->sha1_hex.substr(0, 12),
      .download_url = *src.url,
      .size = ctrl->length,
      .digest = "sha1:" + ctrl->sha1_hex,
      .verification = "zsync-sha1",
      .etag = std::move(fetched->etag),
  };
}

std::expected<std::optional<ResolvedRelease>, std::string> resolve_static_src(
    const HttpClient& client, const UpdateSource& src) {
  if (!src.url || src.url->empty()) return std::unexpected("static source missing URL");
  std::optional<std::string_view> send_etag =
      src.etag ? std::optional<std::string_view>(*src.etag) : std::nullopt;
  auto fetched = client.get_bytes(*src.url,
                                  send_etag,
                                  std::nullopt, std::nullopt, 0, true);
  if (!fetched) return std::unexpected(fetched.error());
  if (fetched->not_modified) return std::nullopt;
  if (!fetched->etag && !fetched->last_modified)
    return std::unexpected("static source has no ETag or Last-Modified, cannot determine version");
  std::string ver = fetched->etag ? strip_etag_quotes(*fetched->etag)
                                  : trim_ascii(fetched->last_modified.value_or(""));
  return ResolvedRelease{
      .version = ver.empty() ? "latest" : ver,
      .download_url = *src.url,
      .size = std::nullopt,
      .digest = std::nullopt,
      .verification = "none",
      .etag = std::move(fetched->etag),
  };
}

std::expected<std::optional<ResolvedRelease>, std::string> resolve_latest(
    const HttpClient& client,
    const AppRecord& app,
    const UpdateSource& src,
    std::optional<std::string_view> github_token,
    std::optional<std::string_view> gitlab_token) {
  AppImageArch arch = parse_arch_str(app.arch);
  if (src.kind == "github") return resolve_github(client, src, arch, github_token);
  if (src.kind == "gitlab") return resolve_gitlab(client, src, arch, gitlab_token);
  if (src.kind == "codeberg" || src.kind == "forgejo") return resolve_forgejo(client, src, arch);
  if (src.kind == "zsync") return resolve_zsync_src(client, src);
  if (src.kind == "static") return resolve_static_src(client, src);
  if (src.kind == "electron-yml") return resolve_electron_yml(client, src, arch);
  return std::unexpected("unsupported update source kind '" + src.kind + "'");
}

std::expected<ResolvedRelease, std::string> resolve_specific_tag(
    const HttpClient& client,
    const AppRecord& app,
    const UpdateSource& src,
    std::string_view tag,
    std::optional<std::string_view> github_token,
    std::optional<std::string_view> gitlab_token) {
  AppImageArch arch = parse_arch_str(app.arch);
  UpdateSource probe = src;
  probe.allow_prereleases = true;
  probe.tag_prefix.reset();

  auto enc_tag = encode_url_path_segment(tag);
  if (!enc_tag) return std::unexpected(enc_tag.error());

  if (src.kind == "github") {
    if (!src.repo || !is_valid_repo_slug(*src.repo, false)) {
      return std::unexpected("invalid GitHub repository");
    }
    std::string api_url = "https://api.github.com/repos/" + *src.repo + "/releases/tags/" + *enc_tag;
    auto fetched = client.get_bytes(api_url, std::nullopt, github_token,
                                    "application/vnd.github+json", kMaxMetadataBytes);
    if (!fetched) return std::unexpected(fetched.error());
    std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
    auto json = Json::parse(sv);
    if (!json) return std::unexpected("failed parsing GitHub release JSON");
    auto res = resolve_gh_like(client, parse_gh_releases(*json), probe, arch, std::nullopt);
    if (!res) return std::unexpected(res.error());
    if (!res->has_value()) return std::unexpected("empty release response");
    return **res;
  }

  if (src.kind == "codeberg" || src.kind == "forgejo") {
    if (!src.repo || !is_valid_repo_slug(*src.repo, false)) {
      return std::unexpected("invalid Codeberg/Forgejo repository");
    }
    std::string base = (src.url && !src.url->empty()) ? *src.url : "https://codeberg.org";
    while (!base.empty() && base.back() == '/') base.pop_back();
    std::string api_url = base + "/api/v1/repos/" + *src.repo + "/releases/tags/" + *enc_tag;
    auto fetched = client.get_bytes(api_url, std::nullopt, std::nullopt, std::nullopt, kMaxMetadataBytes);
    if (!fetched) return std::unexpected(fetched.error());
    std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
    auto json = Json::parse(sv);
    if (!json) return std::unexpected("failed parsing Forgejo release JSON");
    auto res = resolve_gh_like(client, parse_gh_releases(*json), probe, arch, std::nullopt);
    if (!res) return std::unexpected(res.error());
    if (!res->has_value()) return std::unexpected("empty release response");
    return **res;
  }

  if (src.kind == "gitlab") {
    if (!src.repo || !is_valid_repo_slug(*src.repo, true)) {
      return std::unexpected("invalid GitLab repository");
    }
    std::string base = (src.url && !src.url->empty()) ? *src.url : "https://gitlab.com";
    while (!base.empty() && base.back() == '/') base.pop_back();
    std::string gl_host = url_host_lower(base);
    std::optional<std::string_view> scoped_gl_token =
        (gl_host == "gitlab.com") ? gitlab_token : std::nullopt;
    std::string encoded;
    for (char c : *src.repo) {
      if (c == '/') encoded += "%2F";
      else encoded.push_back(c);
    }
    std::string api_url = base + "/api/v4/projects/" + encoded + "/releases/" + *enc_tag;
    auto fetched = client.get_bytes(api_url, std::nullopt, std::nullopt, std::nullopt,
                                    kMaxMetadataBytes, false, scoped_gl_token,
                                    std::optional<std::string_view>("gitlab.com"));
    if (!fetched) return std::unexpected(fetched.error());
    std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
    auto json = Json::parse(sv);
    if (!json || !json->is_object()) return std::unexpected("failed parsing GitLab release JSON");
    const Json* assets = json->find("assets");
    const Json* links = (assets && assets->is_object()) ? assets->find("links") : nullptr;
    if (!links || !links->is_array()) return std::unexpected("no release assets found for tag");
    std::vector<ReleaseAssetCandidate> all_links;
    std::vector<ReleaseAssetCandidate> cands;
    for (const auto& l : links->as_array()) {
      auto name = l.get_string("name");
      auto direct = l.get_string("direct_asset_url");
      auto url = direct ? direct : l.get_string("url");
      if (!name || !url) continue;
      ReleaseAssetCandidate cand{.name = *name, .url = *url};
      all_links.push_back(cand);
      if (to_lower_ascii(*name).ends_with(".appimage") || to_lower_ascii(*url).ends_with(".appimage")) {
        cands.push_back(std::move(cand));
      }
    }
    std::optional<std::string_view> glob =
        (src.filename_glob && !trim_ascii(*src.filename_glob).empty())
            ? std::optional<std::string_view>(*src.filename_glob)
            : std::nullopt;
    auto idx = pick_best_asset_index(cands, glob, arch);
    if (!idx) return std::unexpected("no matching AppImage asset found in GitLab release");
    auto ver = resolve_asset_verification(client, cands[*idx], all_links, arch,
                                          scoped_gl_token, std::optional<std::string_view>("gitlab.com"));
    return ResolvedRelease{
        .version = json->get_string("tag_name").value_or(std::string(tag)),
        .asset_name = cands[*idx].name,
        .download_url = std::move(ver.download_url),
        .digest = std::move(ver.digest),
        .verification = std::move(ver.verification),
    };
  }

  return std::unexpected("selecting a specific version is only supported for GitHub, GitLab, Codeberg, and Forgejo sources");
}

CheckItemResult check_single_app(const HttpClient& client,
                                 const AppRecord& app,
                                 UpdateSource& src,
                                 std::optional<std::string_view> github_token,
                                 std::optional<std::string_view> gitlab_token) {
  src.last_checked_at = now_iso();
  auto resolved = resolve_latest(client, app, src, github_token, gitlab_token);

  CheckItemResult item;
  item.app_id = app.id;
  item.name = app.name;
  item.current_version = app.version;

  if (!resolved) {
    src.last_error = resolved.error();
    item.status = "error";
    item.available_version = src.available_version;
    item.available_url = src.available_url;
    item.available_size = src.available_size;
    item.available_notes = src.available_notes;
    item.available_page_url = src.available_page_url;
    item.verification = src.verification;
    item.error = resolved.error();
    return item;
  }

  if (!resolved->has_value()) {
    // HTTP 304 Not Modified
    src.last_error.reset();
    auto st = evaluate_update_status(
        app.version, app.sha256, src.available_version, src.available_digest, src.tag_prefix);
    item.status = st.available ? "update_available" : "not_modified";
    item.available_version = src.available_version;
    item.available_url = src.available_url;
    item.available_size = src.available_size;
    item.available_notes = src.available_notes;
    item.available_page_url = src.available_page_url;
    item.verification = src.verification;
    item.cached_304 = true;
    item.version_differs = st.version_differs;
    return item;
  }

  const auto& r = **resolved;
  src.last_error.reset();
  src.etag = r.etag;
  auto st = evaluate_update_status(
      app.version, app.sha256, r.version, r.digest, src.tag_prefix);
  if (st.available) {
    src.available_version = r.version;
    src.available_url = r.download_url;
    src.available_size = r.size;
    src.available_digest = r.digest;
    src.available_notes = r.notes;
    src.available_page_url = r.page_url;
    src.verification = r.verification;
  } else {
    src.available_version.reset();
    src.available_url.reset();
    src.available_size.reset();
    src.available_digest.reset();
    src.available_notes.reset();
    src.available_page_url.reset();
    src.verification = r.verification;
  }

  item.version_differs = st.version_differs;
  item.status = st.available ? "update_available" : "up_to_date";
  if (st.available) {
    item.available_version = r.version;
    item.available_url = r.download_url;
    item.available_notes = r.notes;
    item.available_page_url = r.page_url;
  }
  item.available_size = r.size;
  item.verification = r.verification;
  return item;
}

void send_auto_updated_notification(
    const std::vector<std::tuple<std::string, std::string, std::string>>& items) {
  auto ns = which_in_path("notify-send");
  if (!ns || items.empty()) return;

  std::string summary, body;
  if (items.size() == 1) {
    summary = escape_pango_markup(std::get<1>(items[0])) + " updated automatically";
    body = "Verified update to " + escape_pango_markup(std::get<2>(items[0])) + " installed by Capsule.";
  } else {
    summary = std::to_string(items.size()) + " AppImages updated automatically";
    size_t limit = std::min<size_t>(items.size(), 5);
    for (size_t i = 0; i < limit; ++i) {
      if (i > 0) body += ", ";
      body += escape_pango_markup(std::get<1>(items[i])) + " (" + escape_pango_markup(std::get<2>(items[i])) + ")";
    }
    if (items.size() > 5) body += " +" + std::to_string(items.size() - 5) + " more";
  }

  (void)run_cmd_checked(
      {ns->string(), "--app-name=Capsule", "--icon=system-software-update", "--", summary, body}, 5);
}

void send_update_summary_notification(
    const std::vector<std::tuple<std::string, std::string, std::string>>& items) {
  auto ns = which_in_path("notify-send");
  if (!ns || items.empty()) return;

  std::string summary, body;
  if (items.size() == 1) {
    summary = escape_pango_markup(std::get<1>(items[0])) + " update available";
    body = "Version " + escape_pango_markup(std::get<2>(items[0])) + " is ready in Capsule.";
  } else {
    summary = std::to_string(items.size()) + " AppImage updates available";
    size_t limit = std::min<size_t>(items.size(), 5);
    for (size_t i = 0; i < limit; ++i) {
      if (i > 0) body += ", ";
      body += escape_pango_markup(std::get<1>(items[i])) + " (" + escape_pango_markup(std::get<2>(items[i])) + ")";
    }
    if (items.size() > 5) body += " +" + std::to_string(items.size() - 5) + " more";
  }

  (void)run_cmd_checked(
      {ns->string(), "-a", "Capsule", "-i", "software-update-available", "--", summary, body}, 5);
}

} // namespace

Json CheckItemResult::to_json() const {
  Json j = Json::object();
  j["app_id"] = app_id;
  j["name"] = name;
  j["status"] = status;
  j["current_version"] = Json::from_optional(current_version);
  j["available_version"] = Json::from_optional(available_version);
  j["available_url"] = Json::from_optional(available_url);
  j["available_size"] = Json::from_optional(available_size);
  j["available_notes"] = Json::from_optional(available_notes);
  j["available_page_url"] = Json::from_optional(available_page_url);
  j["verification"] = Json::from_optional(verification);
  j["cached_304"] = cached_304;
  j["version_differs"] = version_differs;
  j["error"] = Json::from_optional(error);
  return j;
}

Json ReleaseSummary::to_json() const {
  Json j = Json::object();
  j["tag"] = tag;
  j["published_at"] = Json::from_optional(published_at);
  j["prerelease"] = prerelease;
  j["asset_name"] = asset_name;
  j["size"] = Json::from_optional(size);
  j["verification"] = verification;
  j["page_url"] = Json::from_optional(page_url);
  return j;
}

Json UpdateProgressEvent::to_json() const {
  Json j = Json::object();
  j["event"] = event;
  j["app_id"] = app_id;
  j["stage"] = Json::from_optional(stage);
  j["downloaded"] = Json::from_optional(downloaded);
  j["total"] = Json::from_optional(total);
  j["percent"] = percent ? Json(static_cast<int64_t>(*percent)) : Json(nullptr);
  j["message"] = Json::from_optional(message);
  j["used_delta"] = Json::from_optional(used_delta);
  j["reused_bytes"] = Json::from_optional(reused_bytes);
  j["speed_bps"] = Json::from_optional(speed_bps);
  j["eta_seconds"] = Json::from_optional(eta_seconds);
  return j;
}

Json UpdateApplyResult::to_json() const {
  Json j = Json::object();
  j["app_id"] = app_id;
  j["name"] = name;
  j["previous_version"] = Json::from_optional(previous_version);
  j["new_version"] = Json::from_optional(new_version);
  j["verification"] = verification;
  j["used_delta"] = used_delta;
  j["reused_bytes"] = reused_bytes;
  j["downloaded_bytes"] = downloaded_bytes;
  j["backup_saved"] = backup_saved;
  return j;
}

std::expected<std::string, std::string> encode_url_path_segment(std::string_view raw) {
  std::string trimmed = trim_ascii(raw);
  if (trimmed.empty() || trimmed.size() > 256 || trimmed == "." || trimmed == "..") {
    return std::unexpected("invalid URL path segment");
  }
  std::string out;
  out.reserve(trimmed.size() + 8);
  for (char raw_c : trimmed) {
    unsigned char c = static_cast<unsigned char>(raw_c);
    if (c < 0x20 || c == 0x7F) return std::unexpected("control character in URL path segment");
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      char buf[4];
      std::snprintf(buf, sizeof(buf), "%%%02X", static_cast<unsigned>(c));
      out += buf;
    }
  }
  return out;
}

std::string escape_pango_markup(std::string_view input) {
  std::string out;
  out.reserve(input.size() + 8);
  for (char raw_c : input) {
    switch (raw_c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '\r':
      case '\n': out += ' '; break;
      default: out += raw_c; break;
    }
  }
  return out;
}

std::optional<size_t> pick_best_asset_index(const std::vector<ReleaseAssetCandidate>& assets,
                                            std::optional<std::string_view> glob_pat,
                                            AppImageArch target_arch) {
  AppImageArch arch = (target_arch == AppImageArch::Unknown) ? host_arch() : target_arch;
  std::optional<size_t> best_idx;
  int best_score = -1000;

  for (size_t i = 0; i < assets.size(); ++i) {
    std::string low = to_lower_ascii(assets[i].name);
    if (glob_pat && !glob_pat->empty() && !glob_match_ci(*glob_pat, low)) continue;
    if (is_incompatible_arch(low, arch)) continue;

    int score = 10;
    if (matches_arch(low, arch)) score += 20;
    if (low.find("linux") != std::string::npos) score += 5;
    if (low.find("debug") != std::string::npos || low.find("symbols") != std::string::npos) score -= 10;

    if (!best_idx || score > best_score) {
      best_score = score;
      best_idx = i;
    }
  }
  return best_idx;
}

std::optional<std::string> parse_sha256sums_for_file(std::string_view content,
                                                     std::string_view target_filename) {
  std::string target_low = to_lower_ascii(target_filename);
  size_t non_empty_lines = 0;
  std::optional<std::string> single_hash;

  size_t pos = 0;
  while (pos <= content.size()) {
    size_t nl = content.find('\n', pos);
    std::string_view raw = (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
    std::string line = trim_ascii(raw);
    if (!line.empty() && line.front() != '#') {
      ++non_empty_lines;
      std::istringstream iss(line);
      std::string hash, fname;
      iss >> hash;
      if (is_valid_sha256_hex(hash)) {
        if (iss >> fname) {
          while (!fname.empty() && (fname.front() == '*' || fname.front() == '.')) {
            if (fname.starts_with("./")) fname.erase(0, 2);
            else if (fname.front() == '*') fname.erase(0, 1);
            else break;
          }
          std::string fl = to_lower_ascii(fname);
          std::string base = to_lower_ascii(fs::path(fname).filename().string());
          if (fl == target_low || base == target_low) return to_lower_ascii(hash);
        } else {
          single_hash = to_lower_ascii(hash);
        }
      }
    }
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }

  if (non_empty_lines == 1 && single_hash) return single_hash;
  return std::nullopt;
}

bool is_strong_verification(std::string_view verification) {
  return verification == "sha256" || verification == "sha256sums" ||
         verification == "sha512" || verification == "zsync-sha1" ||
         verification == "zsync+sha256";
}

std::expected<std::vector<CheckItemResult>, std::string> check_updates(
    const Paths& paths,
    Database& db,
    std::optional<std::string_view> target_id,
    bool send_notify,
    bool auto_update) {
  std::vector<AppRecord> apps;
  if (target_id) {
    auto f = db.find_app_by_target(*target_id);
    if (!f) return std::unexpected(f.error());
    if (!*f) return std::unexpected("AppImage '" + std::string(*target_id) + "' not found");
    apps.push_back(**f);
  } else {
    auto list = db.list_apps(false);
    if (!list) return std::unexpected(list.error());
    apps = std::move(*list);
  }

  std::vector<std::pair<AppRecord, UpdateSource>> work;
  std::vector<CheckItemResult> results;

  std::optional<std::map<std::string, UpdateSource>> all_sources;
  if (!target_id) {
    auto srcs = db.get_all_update_sources();
    if (!srcs) return std::unexpected(srcs.error());
    all_sources = std::move(*srcs);
  }

  for (const auto& app : apps) {
    std::optional<UpdateSource> src;
    if (all_sources) {
      if (auto it = all_sources->find(app.id); it != all_sources->end()) src = it->second;
    } else {
      auto single = db.get_update_source(app.id);
      if (!single) return std::unexpected(single.error());
      src = std::move(*single);
    }
    if (src) {
      if (src->pinned) {
        if (target_id) {
          CheckItemResult r;
          r.app_id = app.id;
          r.name = app.name;
          r.status = "pinned";
          r.current_version = app.version;
          results.push_back(std::move(r));
        }
        continue;
      }
      work.emplace_back(app, std::move(*src));
    } else if (target_id) {
      CheckItemResult r;
      r.app_id = app.id;
      r.name = app.name;
      r.status = "no_source";
      r.current_version = app.version;
      r.error = "no update source configured";
      results.push_back(std::move(r));
    }
  }

  if (work.empty()) return results;

  auto gh_token = discover_github_token(&paths);
  auto gl_token = discover_gitlab_token(&paths);
  size_t next_idx = 0;
  std::mutex q_mtx;
  std::mutex r_mtx;
  struct CollectedCheck {
    UpdateSource src;
    CheckItemResult item;
    std::optional<std::string> orig_sha256;
  };
  std::vector<CollectedCheck> collected;
  collected.reserve(work.size());

  size_t workers = std::min(kMaxConcurrency, work.size());
  {
    std::vector<std::jthread> pool;
    pool.reserve(workers);
    for (size_t w = 0; w < workers; ++w) {
      pool.emplace_back([&]() {
        HttpClient client;
        std::optional<std::string_view> ght = gh_token ? std::optional<std::string_view>(*gh_token) : std::nullopt;
        std::optional<std::string_view> glt = gl_token ? std::optional<std::string_view>(*gl_token) : std::nullopt;
        while (true) {
          size_t idx = 0;
          {
            std::lock_guard lk(q_mtx);
            if (next_idx >= work.size()) break;
            idx = next_idx++;
          }
          auto [app, src] = work[idx];
          std::optional<std::string> orig_sha = app.sha256;
          CheckItemResult item = check_single_app(client, app, src, ght, glt);
          std::lock_guard lk(r_mtx);
          collected.push_back(CollectedCheck{std::move(src), std::move(item), std::move(orig_sha)});
        }
      });
    }
  }

  std::vector<std::tuple<std::string, std::string, std::string>> newly_notifiable;
  for (auto& [src, item, orig_sha] : collected) {
    auto lock = AppLock::acquire(paths, src.app_id);
    auto current = db.get_update_source(src.app_id);
    auto app = db.get_app(src.app_id);
    if (!lock || !current || !*current || !src.same_origin(**current) || !app || !*app ||
        (*app)->version != item.current_version || (*app)->sha256 != orig_sha) {
      item.status = "error";
      item.error = "App or source changed during check, please retry";
    } else {
      src.allow_unverified = (*current)->allow_unverified;
      src.pinned = (*current)->pinned;
      src.notified_version = (*current)->notified_version;
      if (src.pinned) {
        item.status = "pinned";
      }
      if (auto ok = db.upsert_update_source(src); !ok) {
        item.status = "error";
        item.error = ok.error();
      }
    }
    if (item.status == "update_available" && item.available_version &&
        src.notified_version != item.available_version) {
      newly_notifiable.emplace_back(item.app_id, item.name, *item.available_version);
    }
    results.push_back(std::move(item));
  }

  std::sort(results.begin(), results.end(), [](const CheckItemResult& a, const CheckItemResult& b) {
    return to_lower_ascii(a.name) < to_lower_ascii(b.name);
  });

  auto settings = db.get_settings(paths);
  std::vector<std::tuple<std::string, std::string, std::string>> auto_updated;
  if (auto_update && settings && settings->auto_update_verified) {
    auto running_map = find_running_for_apps(apps);
    for (auto& item : results) {
      if (item.status != "update_available" || item.version_differs) continue;
      if (!item.verification || !is_strong_verification(*item.verification)) continue;
      if (auto rit = running_map.find(item.app_id); rit != running_map.end() && !rit->second.empty()) continue;
      auto upd = apply_update(paths, db, item.app_id, false, nullptr, std::nullopt, true, true);
      if (upd) {
        item.status = "auto_updated";
        item.current_version = upd->new_version;
        auto_updated.emplace_back(item.app_id, item.name, upd->new_version.value_or("latest"));
        std::erase_if(newly_notifiable, [&](const auto& tup) {
          return std::get<0>(tup) == item.app_id;
        });
      }
    }
  }

  if (send_notify && settings && settings->notify_updates) {
    if (!newly_notifiable.empty()) {
      send_update_summary_notification(newly_notifiable);
      for (const auto& [id, _, ver] : newly_notifiable) {
        (void)db.mark_notified(id, ver);
      }
    }
    if (!auto_updated.empty()) {
      send_auto_updated_notification(auto_updated);
    }
  }

  return results;
}

std::expected<UpdateApplyResult, std::string> apply_update(
    const Paths& paths,
    Database& db,
    std::string_view target,
    bool allow_unverified_override,
    const EventEmitter& emit,
    std::optional<std::string_view> version_override,
    bool verified_only,
    bool skip_running) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  AppRecord app = **found;

  auto lock = AppLock::acquire(paths, app.id);
  if (!lock) return std::unexpected(lock.error());

  if (skip_running) {
    auto running_map = find_running_for_apps({app});
    if (auto it = running_map.find(app.id); it != running_map.end() && !it->second.empty()) {
      return std::unexpected("skipped: '" + app.name + "' is currently running");
    }
  }

  if (auto ok = check_app_destination(db, app); !ok) return std::unexpected(ok.error());
  auto src_res = db.get_update_source(app.id);
  if (!src_res) return std::unexpected(src_res.error());
  if (!*src_res) return std::unexpected("no update source configured for '" + app.name + "'");
  UpdateSource src = **src_res;

  if (src.pinned && !version_override) {
    return std::unexpected("'" + app.name + "' is pinned; unpin it before updating");
  }

  HttpClient client;
  auto gh_token = discover_github_token(&paths);
  auto gl_token = discover_gitlab_token(&paths);
  std::optional<std::string_view> ght = gh_token ? std::optional<std::string_view>(*gh_token) : std::nullopt;
  std::optional<std::string_view> glt = gl_token ? std::optional<std::string_view>(*gl_token) : std::nullopt;

  std::string download_url;
  std::optional<std::string> target_version;
  std::optional<std::string> expected_digest;
  std::optional<uint64_t> expected_size;
  std::string verification = "none";

  if (version_override && !trim_ascii(*version_override).empty()) {
    if (emit) {
      emit(UpdateProgressEvent{.event = "stage", .app_id = app.id, .stage = "checking",
                               .message = "Resolving release " + std::string(*version_override) + "..."});
    }
    auto spec = resolve_specific_tag(client, app, src, trim_ascii(*version_override), ght, glt);
    if (!spec) return std::unexpected(spec.error());
    download_url = spec->download_url;
    target_version = spec->version;
    expected_digest = spec->digest;
    expected_size = spec->size;
    verification = spec->verification;
  } else {
    if (!src.available_url) {
      if (emit) {
        emit(UpdateProgressEvent{.event = "stage", .app_id = app.id, .stage = "checking",
                                 .message = "Checking latest release..."});
      }
      auto item = check_single_app(client, app, src, ght, glt);
      (void)db.upsert_update_source(src);
      if (item.error) return std::unexpected(*item.error);
    }

    if (!src.available_url) return std::unexpected("'" + app.name + "' is already up to date");

    download_url = *src.available_url;
    target_version = src.available_version;
    expected_digest = src.available_digest;
    expected_size = src.available_size;
    verification = src.verification.value_or("none");

    if (target_version) {
      auto st = evaluate_update_status(app.version, app.sha256, target_version, expected_digest, src.tag_prefix);
      if (!st.available) return std::unexpected("available version is not newer");
      if (verified_only && st.version_differs) {
        return std::unexpected("skipped: '" + app.name + "' requires manual version switch");
      }
    }
  }
  bool is_zsync_url = (verification == "zsync-sha1" || verification == "zsync+sha256");
  bool has_crypto = is_zsync_url || expected_digest.has_value();
  if (verified_only) {
    if (!has_crypto || !is_strong_verification(verification)) {
      return std::unexpected("skipped: '" + app.name + "' has no cryptographic checksum or zsync digest");
    }
  } else if (!has_crypto && !(src.allow_unverified || allow_unverified_override)) {
    return std::unexpected(
        "refusing unverified update for '" + app.name +
        "': upstream provides no SHA-256 or zsync checksum (enable 'Allow unverified updates' in Configure)");
  }

  fs::path app_path(app.file_path);
  std::error_code ec;
  fs::create_directories(app_path.parent_path(), ec);

  auto pre_settings = db.get_settings(paths);
  if (!pre_settings) return std::unexpected(pre_settings.error());

  uint64_t need_bytes = expected_size
                            ? (*expected_size + 64ULL * 1024ULL * 1024ULL)
                            : (256ULL * 1024ULL * 1024ULL);
  if (pre_settings->keep_backup && fs::is_regular_file(app_path, ec)) {
    uint64_t old_sz = fs::file_size(app_path, ec);
    if (!ec && old_sz > 0) {
      struct stat dst_st{}, bak_st{};
      fs::create_directories(paths.backups_dir(), ec);
      if (::stat(app_path.parent_path().c_str(), &dst_st) == 0 &&
          ::stat(paths.backups_dir().c_str(), &bak_st) == 0 &&
          dst_st.st_dev == bak_st.st_dev) {
        need_bytes += old_sz;
      } else if (auto bsp = check_free_disk_space(paths.backups_dir(), old_sz + 32ULL * 1024ULL * 1024ULL); !bsp) {
        return std::unexpected(bsp.error());
      }
    }
  }
  if (auto sp = check_free_disk_space(app_path.parent_path(), need_bytes); !sp) {
    return std::unexpected(sp.error());
  }

  std::string tmp_tmpl = (app_path.parent_path() / ".capsule-dl-XXXXXX").string();
  int tmp_fd = ::mkstemp(tmp_tmpl.data());
  if (tmp_fd < 0) return std::unexpected("failed to create temp download file");
  ::close(tmp_fd);
  fs::path tmp_path(tmp_tmpl);
  struct TmpCleanup {
    fs::path p;
    ~TmpCleanup() {
      std::error_code e;
      fs::remove(p, e);
    }
  } tmp_guard{tmp_path};

  if (emit) {
    emit(UpdateProgressEvent{.event = "stage", .app_id = app.id, .stage = "downloading",
                             .downloaded = 0, .total = expected_size, .percent = 0,
                             .message = "Downloading " + target_version.value_or("update") + "..."});
  }

  uint8_t last_pct = 255;
  auto dl_start = std::chrono::steady_clock::now();
  auto last_emit = dl_start;
  DownloadSummary summary;
  bool used_delta = false;
  uint64_t reused_bytes = 0;
  uint64_t downloaded_bytes = 0;

  auto prog = [&](uint64_t done, std::optional<uint64_t> total) {
    uint8_t pct = (total && *total > 0)
                      ? static_cast<uint8_t>(std::min<uint64_t>(100, (done * 100) / *total))
                      : 0;
    auto now = std::chrono::steady_clock::now();
    auto since_last_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_emit).count();
    if ((pct != last_pct || since_last_ms >= 400) && emit) {
      last_pct = pct;
      last_emit = now;
      auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - dl_start).count();
      std::optional<uint64_t> bps;
      std::optional<uint64_t> eta;
      if (elapsed_ms >= 250 && done > 0) {
        uint64_t rate = (done * 1000ULL) / static_cast<uint64_t>(elapsed_ms);
        bps = rate;
        if (rate > 0 && total && *total > done) {
          eta = (*total - done) / rate;
        }
      }
      emit(UpdateProgressEvent{.event = "progress", .app_id = app.id, .stage = "downloading",
                               .downloaded = done, .total = total, .percent = pct,
                               .used_delta = is_zsync_url, .speed_bps = bps, .eta_seconds = eta});
    }
  };

  if (is_zsync_url) {
    auto ctrl = fetch_zsync_control(client, download_url);
    if (!ctrl) return std::unexpected(ctrl.error());
    std::optional<fs::path> seed = fs::is_regular_file(app_path, ec) ? std::optional<fs::path>(app_path) : std::nullopt;
    auto rep = download_with_zsync(client, *ctrl, seed, tmp_path, prog);
    if (!rep) return std::unexpected(rep.error());
    summary = std::move(rep->summary);
    used_delta = rep->used_delta;
    reused_bytes = rep->reused_bytes;
    downloaded_bytes = rep->downloaded_bytes;
  } else {
    uint32_t hflags = kHashSha256;
    if (expected_digest && expected_digest->starts_with("sha1:")) hflags |= kHashSha1;
    if (expected_digest && expected_digest->starts_with("sha512:")) hflags |= kHashSha512;
    auto dl = client.download_to_file(download_url, tmp_path, kMaxDownloadBytes, prog, hflags);
    if (!dl) return std::unexpected(dl.error());
    summary = std::move(*dl);
    downloaded_bytes = summary.bytes;
  }

  if (emit) {
    emit(UpdateProgressEvent{.event = "stage", .app_id = app.id, .stage = "verifying",
                             .downloaded = summary.bytes, .total = summary.bytes, .percent = 100,
                             .message = "Verifying integrity and ELF format...",
                             .used_delta = used_delta, .reused_bytes = reused_bytes});
  }

  if (expected_digest) {
    if (expected_digest->starts_with("sha256:")) {
      std::string exp = to_lower_ascii(expected_digest->substr(7));
      if (to_lower_ascii(summary.sha256) != exp) {
        return std::unexpected("SHA-256 mismatch for '" + app.name + "'");
      }
    } else if (expected_digest->starts_with("sha512:")) {
      std::string exp = to_lower_ascii(expected_digest->substr(7));
      if (to_lower_ascii(summary.sha512) != exp) {
        return std::unexpected("SHA-512 mismatch for '" + app.name + "'");
      }
    } else if (expected_digest->starts_with("sha1:")) {
      std::string exp = to_lower_ascii(expected_digest->substr(5));
      if (to_lower_ascii(summary.sha1) != exp) {
        return std::unexpected("SHA-1 mismatch for '" + app.name + "'");
      }
    } else {
      return std::unexpected("unsupported digest algorithm for '" + app.name + "'");
    }
  }

  auto insp = inspect_appimage(tmp_path);
  if (!insp || !format_is_valid(insp->format)) {
    return std::unexpected("downloaded file is not a valid AppImage");
  }

  auto settings = db.get_settings(paths);
  if (!settings) return std::unexpected(settings.error());
  if (auto ok = check_app_destination(db, app); !ok) return std::unexpected(ok.error());
  if (skip_running) {
    auto running_map = find_running_for_apps({app});
    if (auto it = running_map.find(app.id); it != running_map.end() && !it->second.empty()) {
      return std::unexpected("skipped: '" + app.name + "' is currently running");
    }
  }
  auto previous_backup = app.backup_path;
  std::optional<fs::path> new_backup_path;
  bool backup_saved = false;
  ec.clear();
  if (settings->keep_backup && fs::is_regular_file(app_path, ec)) {
    auto bp = paths.backup_path_for(app.id);
    if (!bp) return std::unexpected(bp.error());
    // Keep the previous rollback file intact until the new record is committed.
    if (previous_backup && *bp == *previous_backup) *bp += ".next";
    std::string backup_sha;
    auto saved = atomic_install_file(app_path, *bp, 0755, nullptr, true, &backup_sha);
    if (!saved) return std::unexpected("cannot save rollback backup: " + saved.error());
    new_backup_path = *bp;
    app.backup_path = bp->string();
    app.backup_version = app.version;
    app.backup_sha256 = std::move(backup_sha);
    backup_saved = true;
  } else {
    if (ec && ec != std::errc::no_such_file_or_directory) return std::unexpected(ec.message());
    if (!settings->keep_backup) {
      app.backup_path.reset();
      app.backup_version.reset();
      app.backup_sha256.reset();
    }
  }

  if (emit) {
    emit(UpdateProgressEvent{.event = "stage", .app_id = app.id, .stage = "installing",
                             .downloaded = summary.bytes, .total = summary.bytes, .percent = 100,
                             .message = "Installing update atomically...",
                             .used_delta = used_delta, .reused_bytes = reused_bytes});
  }

  if (auto ok = atomic_promote_file(tmp_path, app_path, 0755, [&]() -> std::expected<void, std::string> {
        if (skip_running) {
          auto running_map = find_running_for_apps({app});
          if (auto it = running_map.find(app.id); it != running_map.end() && !it->second.empty()) {
            return std::unexpected("skipped: '" + app.name + "' is currently running");
          }
        } else {
          quit_app(app_path, std::chrono::seconds(5));
        }
        return {};
      });
      !ok) {
    if (new_backup_path) {
      std::error_code rm_ec;
      fs::remove(*new_backup_path, rm_ec);
    }
    return std::unexpected(ok.error());
  }

  std::string desktop_error;
  std::optional<std::string> prev_ver = app.version;
  std::optional<std::string> old_icon_path = app.icon_path;
  std::optional<fs::path> new_icon_written;
  std::optional<DesktopFile> pending_desktop;
  auto prof_res = db.get_launch_profile(app.id);
  if (auto extracted = extract_metadata(app_path); extracted) {
    std::optional<fs::path> ic;
    if (extracted->icon) {
      fs::path ip = paths.icons_dir() / (app.id + "." + std::string(icon_kind_ext(extracted->icon->kind)));
      if (atomic_write_bytes(ip, extracted->icon->bytes, 0644)) {
        new_icon_written = ip;
        app.icon_path = ip.string();
        ic = ip;
      }
    } else if (app.icon_path) {
      ic = fs::path(*app.icon_path);
    }
    DesktopFile df = extracted->desktop;
    if (!app.custom_name || trim_ascii(*app.custom_name).empty()) {
      auto pv = extracted->to_preview(app_path);
      if (!pv.name.empty()) app.name = pv.name;
    } else {
      app.name = *app.custom_name;
    }
    df.rewrite_for_capsule(resolve_capsule_bin(paths), app.id, app_path, ic, app.name);
    if (prof_res && !trim_ascii(prof_res->custom_wm_class).empty()) {
      df.set("StartupWMClass", sanitize_desktop_value(trim_ascii(prof_res->custom_wm_class)));
    }
    if (app.hidden) df.set("NoDisplay", "true");
    pending_desktop = std::move(df);
    app.format = std::string(format_to_str(extracted->inspection.format));
    app.arch = std::string(arch_to_str(extracted->inspection.arch));
  }

  if (target_version) app.version = target_version;
  app.sha256 = summary.sha256;
  app.size_bytes = summary.bytes;
  app.file_mtime = file_mtime_seconds(app_path);
  app.updated_at = now_iso();

  if (auto ok = db.upsert_app(app); !ok) {
    if (new_backup_path && fs::is_regular_file(*new_backup_path, ec)) {
      if (atomic_install_file(*new_backup_path, app_path, 0755, nullptr, true)) {
        fs::remove(*new_backup_path, ec);
      }
    }
    if (new_icon_written && (!old_icon_path || *old_icon_path != new_icon_written->string())) {
      fs::remove(*new_icon_written, ec);
    }
    return std::unexpected(ok.error());
  }
  if (old_icon_path && app.icon_path && *old_icon_path != *app.icon_path) {
    if (auto old_c = ensure_contained(*old_icon_path, paths.icons_dir()); old_c) {
      fs::remove(*old_c, ec);
    }
  }
  if (pending_desktop) {
    if (auto ok = write_desktop(app.desktop_path, *pending_desktop, app.id); !ok) {
      desktop_error = ok.error();
    }
  }
  if (prof_res && prof_res->autostart) {
    (void)set_app_autostart(paths, app, true, prof_res->autostart_delay);
  }
  if (previous_backup && previous_backup != app.backup_path &&
      fs::path(*previous_backup).parent_path() == paths.backups_dir()) fs::remove(*previous_backup, ec);
  if (auto ok = db.clear_available_update(app.id); !ok) return std::unexpected(ok.error());
  if (!desktop_error.empty()) return std::unexpected("updated, but desktop update failed: " + desktop_error);

  if (emit) {
    emit(UpdateProgressEvent{.event = "done", .app_id = app.id, .stage = "done",
                             .downloaded = summary.bytes, .total = summary.bytes, .percent = 100,
                             .message = "Updated " + app.name + " cleanly",
                             .used_delta = used_delta, .reused_bytes = reused_bytes});
  }

  return UpdateApplyResult{
      .app_id = app.id,
      .name = app.name,
      .previous_version = prev_ver,
      .new_version = app.version,
      .verification = verification,
      .used_delta = used_delta,
      .reused_bytes = reused_bytes,
      .downloaded_bytes = downloaded_bytes,
      .backup_saved = backup_saved,
  };
}

Json RepoResolvePreview::to_json() const {
  Json j = Json::object();
  j["is_repo"] = true;
  j["kind"] = kind;
  j["repo"] = repo;
  j["version"] = version;
  j["asset_name"] = asset_name;
  j["download_url"] = download_url;
  j["file_size"] = size.value_or(0);
  j["digest"] = Json::from_optional(digest);
  j["verification"] = verification;
  j["suggested_id"] = suggested_id;
  j["name"] = name;
  j["format"] = kind + ":" + repo;
  j["arch"] = std::string(arch_to_str(host_arch()));
  j["synthetic_fallback"] = false;
  j["warnings"] = Json::array();
  return j;
}

bool is_valid_repo_slug(std::string_view repo, bool allow_subgroups) {
  if (repo.empty() || repo.size() > 256) return false;
  if (repo.front() == '/' || repo.back() == '/') return false;
  size_t segments = 0;
  size_t i = 0;
  while (i < repo.size()) {
    size_t slash = repo.find('/', i);
    std::string_view seg = (slash == std::string_view::npos) ? repo.substr(i) : repo.substr(i, slash - i);
    if (seg.empty() || seg == "." || seg == "..") return false;
    for (char raw_c : seg) {
      unsigned char c = static_cast<unsigned char>(raw_c);
      if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.')) return false;
    }
    ++segments;
    if (slash == std::string_view::npos) break;
    i = slash + 1;
  }
  return allow_subgroups ? (segments >= 2) : (segments == 2);
}

std::optional<RepoSpec> parse_repo_input(std::string_view raw) {
  std::string s = trim_ascii(raw);
  if (s.empty()) return std::nullopt;
  std::string low = to_lower_ascii(s);

  // Direct AppImage/zsync asset download URLs are NOT repo specs
  if (low.ends_with(".appimage") || low.ends_with(".zsync")) return std::nullopt;

  auto is_slug_seg = [](std::string_view seg) {
    if (seg.empty() || seg == "." || seg == "..") return false;
    for (char raw_c : seg) {
      unsigned char c = static_cast<unsigned char>(raw_c);
      if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.')) return false;
    }
    return true;
  };

  auto strip_git_slash = [](std::string r) {
    while (!r.empty() && r.back() == '/') r.pop_back();
    if (r.ends_with(".git")) r.resize(r.size() - 4);
    return r;
  };

  // Explicit prefixed form: github:owner/repo, gitlab:group/proj, codeberg:owner/repo
  for (std::string_view pfx : {"github:", "gitlab:", "codeberg:"}) {
    if (low.starts_with(pfx)) {
      std::string kind(pfx.substr(0, pfx.size() - 1));
      std::string rest = strip_git_slash(trim_ascii(std::string_view(s).substr(pfx.size())));
      if (is_valid_repo_slug(rest, kind == "gitlab")) {
        return RepoSpec{.kind = kind, .repo = rest};
      }
      return std::nullopt;
    }
  }

  // Full HTTPS repository URLs
  auto parse_host_repo = [&](std::string_view prefix, std::string_view kind) -> std::optional<RepoSpec> {
    if (!low.starts_with(prefix)) return std::nullopt;
    std::string_view rest = std::string_view(s).substr(prefix.size());
    size_t q = rest.find_first_of("?#");
    if (q != std::string_view::npos) rest = rest.substr(0, q);
    std::string rest_low = to_lower_ascii(rest);
    if (rest_low.ends_with(".appimage") || rest_low.ends_with(".zsync")) return std::nullopt;
    std::vector<std::string_view> parts;
    size_t i = 0;
    while (i < rest.size()) {
      while (i < rest.size() && rest[i] == '/') ++i;
      size_t st = i;
      while (i < rest.size() && rest[i] != '/') ++i;
      if (i > st) parts.push_back(rest.substr(st, i - st));
    }
    if (parts.size() < 2) return std::nullopt;
    if (kind == "gitlab") {
      size_t end = parts.size();
      for (size_t idx = 0; idx < parts.size(); ++idx) {
        if (parts[idx] == "-") {
          if (idx + 3 < parts.size() && parts[idx + 1] == "releases" && parts[idx + 3] == "downloads") {
            return std::nullopt;
          }
          end = idx;
          break;
        }
      }
      if (end < 2 || end > 8) return std::nullopt;
      std::string joined;
      for (size_t idx = 0; idx < end; ++idx) {
        std::string seg = (idx + 1 == end) ? strip_git_slash(std::string(parts[idx])) : std::string(parts[idx]);
        if (!is_slug_seg(seg)) return std::nullopt;
        if (!joined.empty()) joined.push_back('/');
        joined += seg;
      }
      return RepoSpec{.kind = "gitlab", .repo = std::move(joined)};
    }
    if (parts.size() >= 4 && parts[2] == "releases" && parts[3] == "download") return std::nullopt;
    std::string owner(parts[0]);
    std::string repo = strip_git_slash(std::string(parts[1]));
    if (!is_slug_seg(owner) || !is_slug_seg(repo)) return std::nullopt;
    return RepoSpec{.kind = std::string(kind), .repo = owner + "/" + repo};
  };

  if (auto r = parse_host_repo("https://github.com/", "github")) return r;
  if (auto r = parse_host_repo("https://www.github.com/", "github")) return r;
  if (auto r = parse_host_repo("https://gitlab.com/", "gitlab")) return r;
  if (auto r = parse_host_repo("https://www.gitlab.com/", "gitlab")) return r;
  if (auto r = parse_host_repo("https://codeberg.org/", "codeberg")) return r;

  // Bare "owner/repo" shorthand (only if it does not look like a local filesystem path)
  if (!s.starts_with('/') && !s.starts_with('.') && !s.starts_with('~') &&
      s.find("://") == std::string::npos) {
    size_t first_sl = s.find('/');
    size_t last_sl = s.rfind('/');
    if (first_sl != std::string::npos && first_sl == last_sl) {
      std::string_view owner = std::string_view(s).substr(0, first_sl);
      std::string repo = strip_git_slash(s.substr(first_sl + 1));
      if (is_slug_seg(owner) && is_slug_seg(repo)) {
        std::error_code ec;
        if (!fs::exists(s, ec)) {
          return RepoSpec{.kind = "github", .repo = std::string(owner) + "/" + repo};
        }
      }
    }
  }
  return std::nullopt;
}

std::optional<UpdateSource> infer_source_from_download_url(std::string_view url, bool allow_unverified) {
  std::string s = trim_ascii(url);
  std::string low = to_lower_ascii(s);
  if (!low.starts_with("https://")) return std::nullopt;
  std::string_view after_scheme = std::string_view(s).substr(8);
  size_t host_end = after_scheme.find_first_of("/?#");
  std::string_view authority =
      (host_end == std::string_view::npos) ? after_scheme : after_scheme.substr(0, host_end);
  if (authority.empty() || authority.find('@') != std::string_view::npos) return std::nullopt;

  std::string_view no_qf = s;
  size_t qf = no_qf.find_first_of("?#");
  if (qf != std::string_view::npos) no_qf = no_qf.substr(0, qf);
  std::string no_qf_low = to_lower_ascii(no_qf);

  auto split_path = [](std::string_view p) {
    std::vector<std::string_view> parts;
    size_t i = 0;
    while (i < p.size()) {
      while (i < p.size() && p[i] == '/') ++i;
      size_t st = i;
      while (i < p.size() && p[i] != '/') ++i;
      if (i > st) parts.push_back(p.substr(st, i - st));
    }
    return parts;
  };

  for (auto [prefix, kind] : std::vector<std::pair<std::string_view, std::string_view>>{
           {"https://github.com/", "github"},
           {"https://www.github.com/", "github"},
           {"https://codeberg.org/", "codeberg"},
       }) {
    if (!no_qf_low.starts_with(prefix)) continue;
    auto parts = split_path(no_qf.substr(prefix.size()));
    bool is_dl = (parts.size() >= 6 && parts[2] == "releases" && parts[3] == "download") ||
                 (parts.size() >= 6 && parts[2] == "releases" && parts[3] == "latest" && parts[4] == "download");
    if (is_dl) {
      std::string slug = std::string(parts[0]) + "/" + std::string(parts[1]);
      if (is_valid_repo_slug(slug, false)) {
        UpdateSource src;
        src.kind = std::string(kind);
        src.repo = std::move(slug);
        return src;
      }
    }
  }

  for (std::string_view gl_prefix : {"https://gitlab.com/", "https://www.gitlab.com/"}) {
    if (!no_qf_low.starts_with(gl_prefix)) continue;
    std::string_view rest = no_qf.substr(gl_prefix.size());
    size_t rel_pos = rest.find("/-/releases/");
    if (rel_pos != std::string_view::npos && rel_pos > 0) {
      std::string slug(rest.substr(0, rel_pos));
      if (is_valid_repo_slug(slug, true)) {
        UpdateSource src;
        src.kind = "gitlab";
        src.repo = std::move(slug);
        return src;
      }
    }
  }

  if (no_qf_low.ends_with(".zsync")) {
    UpdateSource src;
    src.kind = "zsync";
    src.url = s;
    return src;
  }

  if (allow_unverified) {
    UpdateSource src;
    src.kind = "static";
    src.url = s;
    src.allow_unverified = true;
    return src;
  }
  return std::nullopt;
}

std::expected<RepoResolvePreview, std::string> resolve_repo_for_install(
    const RepoSpec& spec,
    std::optional<std::string_view> filename_glob,
    std::optional<std::string_view> tag_prefix,
    bool allow_prereleases,
    const Paths* paths) {
  HttpClient client;
  auto gh_token = discover_github_token(paths);
  auto gl_token = discover_gitlab_token(paths);

  UpdateSource src;
  src.kind = spec.kind;
  src.repo = spec.repo;
  src.url = spec.base_url;
  if (filename_glob && !filename_glob->empty()) src.filename_glob = std::string(*filename_glob);
  if (tag_prefix && !tag_prefix->empty()) src.tag_prefix = std::string(*tag_prefix);
  src.allow_prereleases = allow_prereleases;

  AppRecord dummy;
  dummy.arch = std::string(arch_to_str(host_arch()));

  auto resolved = resolve_latest(
      client, dummy, src,
      gh_token ? std::optional<std::string_view>(*gh_token) : std::nullopt,
      gl_token ? std::optional<std::string_view>(*gl_token) : std::nullopt);
  if (!resolved) return std::unexpected(resolved.error());
  if (!resolved->has_value()) return std::unexpected("unexpected empty release response");

  const auto& r = **resolved;
  std::string repo_name = spec.repo.substr(spec.repo.rfind('/') + 1);
  std::string asset = r.asset_name.empty() ? (repo_name + ".AppImage") : r.asset_name;

  RepoResolvePreview out;
  out.kind = spec.kind;
  out.repo = spec.repo;
  out.version = r.version;
  out.asset_name = asset;
  out.download_url = r.download_url;
  out.size = r.size;
  out.digest = r.digest;
  out.verification = r.verification;
  out.suggested_id = slugify(repo_name);
  out.name = friendly_name_from_filename(asset);
  return out;
}

std::expected<AppRecord, std::string> install_from_repo(
    const Paths& paths,
    Database& db,
    const RepoSpec& spec,
    std::optional<std::string_view> filename_glob,
    std::optional<std::string_view> tag_prefix,
    bool allow_prereleases,
    bool allow_unverified,
    const IntegrateOptions& integrate_opts,
    const EventEmitter& emit) {
  if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
  auto settings_res = db.get_settings(paths);
  if (!settings_res) return std::unexpected(settings_res.error());
  fs::path appimages_dir = settings_res->resolved_appimages_dir(paths);
  std::error_code ec;
  fs::create_directories(appimages_dir, ec);

  if (emit) {
    emit(UpdateProgressEvent{.event = "stage", .app_id = spec.repo, .stage = "resolving",
                             .message = "Resolving latest release for " + spec.repo + "..."});
  }

  auto resolved = resolve_repo_for_install(spec, filename_glob, tag_prefix, allow_prereleases, &paths);
  if (!resolved) return std::unexpected(resolved.error());

  bool is_zsync_url = (resolved->verification == "zsync-sha1" || resolved->verification == "zsync+sha256");
  bool has_crypto = is_zsync_url || resolved->digest.has_value();
  if (!has_crypto && !allow_unverified) {
    return std::unexpected(
        "refusing unverified install from '" + spec.repo +
        "': release provides no SHA-256 or zsync checksum (enable 'Allow unverified downloads' to proceed)");
  }

  uint64_t need_bytes = resolved->size
                            ? (*resolved->size + 64ULL * 1024ULL * 1024ULL)
                            : (256ULL * 1024ULL * 1024ULL);
  if (auto sp = check_free_disk_space(appimages_dir, need_bytes); !sp) {
    return std::unexpected(sp.error());
  }

  auto dl_gate = AppLock::acquire_shared_gate(paths);
  if (!dl_gate) return std::unexpected(dl_gate.error());

  std::string tmp_tmpl = (appimages_dir / ".capsule-repo-XXXXXX").string();
  int tmp_fd = ::mkstemp(tmp_tmpl.data());
  if (tmp_fd < 0) return std::unexpected("failed to create temp file for download");
  ::close(tmp_fd);
  fs::path tmp_path(tmp_tmpl);
  struct Guard {
    fs::path p;
    ~Guard() { std::error_code e; fs::remove(p, e); }
  } guard{tmp_path};

  if (emit) {
    emit(UpdateProgressEvent{.event = "stage", .app_id = resolved->suggested_id, .stage = "downloading",
                             .downloaded = 0, .total = resolved->size, .percent = 0,
                             .message = "Downloading " + resolved->asset_name + "..."});
  }

  HttpClient client;
  uint8_t last_pct = 255;
  auto dl_start = std::chrono::steady_clock::now();
  auto last_emit = dl_start;
  auto prog = [&](uint64_t done, std::optional<uint64_t> total) {
    uint8_t pct = (total && *total > 0)
                      ? static_cast<uint8_t>(std::min<uint64_t>(100, (done * 100) / *total))
                      : 0;
    auto now = std::chrono::steady_clock::now();
    auto since_last_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_emit).count();
    if ((pct != last_pct || since_last_ms >= 400) && emit) {
      last_pct = pct;
      last_emit = now;
      auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - dl_start).count();
      std::optional<uint64_t> bps;
      std::optional<uint64_t> eta;
      if (elapsed_ms >= 250 && done > 0) {
        uint64_t rate = (done * 1000ULL) / static_cast<uint64_t>(elapsed_ms);
        bps = rate;
        if (rate > 0 && total && *total > done) eta = (*total - done) / rate;
      }
      emit(UpdateProgressEvent{.event = "progress", .app_id = resolved->suggested_id,
                               .stage = "downloading", .downloaded = done, .total = total,
                               .percent = pct, .speed_bps = bps, .eta_seconds = eta});
    }
  };

  DownloadSummary summary;
  if (is_zsync_url) {
    auto ctrl = fetch_zsync_control(client, resolved->download_url);
    if (!ctrl) return std::unexpected(ctrl.error());
    auto rep = download_with_zsync(client, *ctrl, std::nullopt, tmp_path, prog);
    if (!rep) return std::unexpected(rep.error());
    summary = std::move(rep->summary);
  } else {
    uint32_t hflags = kHashSha256;
    if (resolved->digest && resolved->digest->starts_with("sha1:")) hflags |= kHashSha1;
    if (resolved->digest && resolved->digest->starts_with("sha512:")) hflags |= kHashSha512;
    auto dl = client.download_to_file(resolved->download_url, tmp_path, kMaxDownloadBytes, prog, hflags);
    if (!dl) return std::unexpected(dl.error());
    summary = std::move(*dl);
  }

  if (resolved->digest) {
    if (resolved->digest->starts_with("sha256:")) {
      std::string exp = to_lower_ascii(resolved->digest->substr(7));
      if (to_lower_ascii(summary.sha256) != exp) {
        return std::unexpected("SHA-256 mismatch downloading " + resolved->asset_name);
      }
    } else if (resolved->digest->starts_with("sha512:")) {
      std::string exp = to_lower_ascii(resolved->digest->substr(7));
      if (to_lower_ascii(summary.sha512) != exp) {
        return std::unexpected("SHA-512 mismatch downloading " + resolved->asset_name);
      }
    } else if (resolved->digest->starts_with("sha1:")) {
      std::string exp = to_lower_ascii(resolved->digest->substr(5));
      if (to_lower_ascii(summary.sha1) != exp) {
        return std::unexpected("SHA-1 mismatch downloading " + resolved->asset_name);
      }
    } else {
      return std::unexpected("unsupported digest algorithm downloading " + resolved->asset_name);
    }
  }

  auto insp = inspect_appimage(tmp_path);
  if (!insp || !format_is_valid(insp->format)) {
    return std::unexpected("downloaded asset is not a valid AppImage");
  }

  // Clean filename inside appimages_dir
  std::string safe_fname = fs::path(resolved->asset_name).filename().string();
  if (safe_fname.size() <= 9 || safe_fname.front() == '.' || !to_lower_ascii(safe_fname).ends_with(".appimage")) {
    safe_fname = resolved->suggested_id + ".AppImage";
  }
  IntegrateOptions opts = integrate_opts;
  opts.download_name = safe_fname;
  opts.precomputed_sha256 = summary.sha256;
  if (!opts.version_override) opts.version_override = resolved->version;

  // Automatically configure UpdateSource so updates work from day 1!
  UpdateSource src;
  src.kind = spec.kind;
  src.repo = spec.repo;
  src.url = spec.base_url;
  if (filename_glob && !filename_glob->empty()) src.filename_glob = std::string(*filename_glob);
  if (tag_prefix && !tag_prefix->empty()) src.tag_prefix = std::string(*tag_prefix);
  src.allow_prereleases = allow_prereleases;
  src.allow_unverified = allow_unverified;
  opts.source = src;
  return integrate_appimage(paths, db, tmp_path, opts);
}

std::expected<ElectronYmlRelease, std::string> parse_electron_latest_yml(
    std::string_view content,
    std::string_view base_url,
    std::optional<std::string_view> filename_glob,
    AppImageArch target_arch) {
  struct FileItem {
    std::string url;
    std::optional<std::string> sha512;
    std::optional<uint64_t> size;
  };
  std::string version;
  std::optional<std::string> top_path;
  std::optional<std::string> top_sha512;
  std::vector<FileItem> files;
  std::string notes_buf;

  bool in_files = false;
  bool in_notes = false;
  size_t notes_indent = 0;

  size_t pos = 0;
  while (pos <= content.size()) {
    size_t nl = content.find('\n', pos);
    std::string_view raw = (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
    if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);

    size_t indent = 0;
    while (indent < raw.size() && (raw[indent] == ' ' || raw[indent] == '\t')) ++indent;
    std::string_view trimmed = raw.substr(indent);

    if (in_notes) {
      if (trimmed.empty()) {
        if (notes_buf.size() < kMaxNotesBytes) notes_buf.push_back('\n');
      } else if ((notes_indent > 0 && indent >= notes_indent) || (notes_indent == 0 && indent > 0)) {
        if (notes_indent == 0) notes_indent = indent;
        std::string_view slice = (indent >= notes_indent) ? raw.substr(notes_indent) : trimmed;
        if (notes_buf.size() < kMaxNotesBytes) {
          notes_buf.append(slice);
          notes_buf.push_back('\n');
        }
      } else {
        in_notes = false;
      }
    }

    if (!in_notes && !trimmed.empty() && trimmed.front() != '#') {
      if (indent == 0) {
        in_files = false;
        size_t colon = trimmed.find(':');
        if (colon != std::string_view::npos && colon > 0) {
          std::string key = to_lower_ascii(trim_ascii(trimmed.substr(0, colon)));
          std::string val = trim_ascii(trimmed.substr(colon + 1));
          if (key == "version") version = strip_yaml_quotes(val);
          else if (key == "path") top_path = strip_yaml_quotes(val);
          else if (key == "sha512") top_sha512 = strip_yaml_quotes(val);
          else if (key == "files") in_files = true;
          else if (key == "releasenotes") {
            if (val == "|" || val == "|-" || val == ">" || val == ">-") {
              in_notes = true;
              notes_indent = 0;
            } else if (!val.empty()) {
              notes_buf = strip_yaml_quotes(val);
            }
          }
        }
      } else if (in_files) {
        bool starts_item = trimmed.starts_with("- ");
        std::string kv_buf = starts_item ? trim_ascii(trimmed.substr(2)) : std::string(trimmed);
        std::string_view kv = kv_buf;
        if (starts_item) files.emplace_back();
        if (!files.empty()) {
          size_t colon = kv.find(':');
          if (colon != std::string_view::npos && colon > 0) {
            std::string key = to_lower_ascii(trim_ascii(kv.substr(0, colon)));
            std::string val = strip_yaml_quotes(kv.substr(colon + 1));
            if (key == "url") files.back().url = val;
            else if (key == "sha512") files.back().sha512 = val;
            else if (key == "size") {
              try { files.back().size = std::stoull(val); } catch (...) {}
            }
          }
        }
      }
    }
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }

  if (version.empty()) return std::unexpected("electron-yml manifest missing version");

  std::vector<ReleaseAssetCandidate> cands;
  std::vector<const FileItem*> refs;
  for (const auto& f : files) {
    if (f.url.empty()) continue;
    if (to_lower_ascii(f.url).ends_with(".appimage")) {
      ReleaseAssetCandidate c;
      c.name = fs::path(f.url).filename().string();
      c.url = f.url;
      c.size = f.size;
      cands.push_back(std::move(c));
      refs.push_back(&f);
    }
  }

  std::string chosen_rel;
  std::optional<std::string> chosen_b64;
  std::optional<uint64_t> chosen_size;
  if (!cands.empty()) {
    if (auto idx = pick_best_asset_index(cands, filename_glob, target_arch); idx) {
      chosen_rel = refs[*idx]->url;
      chosen_b64 = refs[*idx]->sha512;
      chosen_size = refs[*idx]->size;
    } else {
      return std::unexpected("no matching AppImage entry in electron-yml manifest");
    }
  } else if (top_path && to_lower_ascii(*top_path).ends_with(".appimage")) {
    ReleaseAssetCandidate tc;
    tc.name = fs::path(*top_path).filename().string();
    tc.url = *top_path;
    std::vector<ReleaseAssetCandidate> top_cands{std::move(tc)};
    if (!pick_best_asset_index(top_cands, filename_glob, target_arch)) {
      return std::unexpected("no matching AppImage entry in electron-yml manifest");
    }
    chosen_rel = *top_path;
    chosen_b64 = top_sha512;
  } else {
    return std::unexpected("no matching AppImage entry in electron-yml manifest");
  }

  auto resolved_url = resolve_relative_url(base_url, chosen_rel);
  if (!resolved_url) return std::unexpected(resolved_url.error());

  std::optional<std::string> sha512_hex;
  if (chosen_b64) {
    if (is_valid_sha512_hex(*chosen_b64)) sha512_hex = to_lower_ascii(*chosen_b64);
    else sha512_hex = base64_to_sha512_hex(*chosen_b64);
  }

  return ElectronYmlRelease{
      .version = std::move(version),
      .asset_name = fs::path(chosen_rel).filename().string(),
      .download_url = std::move(*resolved_url),
      .size = chosen_size,
      .sha512_hex = std::move(sha512_hex),
      .release_notes = sanitize_release_notes(notes_buf.empty() ? std::nullopt : std::optional<std::string>(notes_buf)),
  };
}

std::expected<std::vector<ReleaseSummary>, std::string> list_releases(
    const Paths& paths,
    const Database& db,
    std::string_view target,
    size_t limit) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  const AppRecord& app = **found;

  auto src_res = db.get_update_source(app.id);
  if (!src_res) return std::unexpected(src_res.error());
  if (!*src_res) return std::unexpected("no update source configured for '" + app.name + "'");
  const UpdateSource& src = **src_res;

  limit = std::clamp<size_t>(limit, 1, 50);
  AppImageArch arch = parse_arch_str(app.arch);
  std::optional<std::string_view> glob =
      (src.filename_glob && !trim_ascii(*src.filename_glob).empty())
          ? std::optional<std::string_view>(*src.filename_glob)
          : std::nullopt;

  HttpClient client;
  auto gh_token = discover_github_token(&paths);
  auto gl_token = discover_gitlab_token(&paths);
  std::optional<std::string_view> ght = gh_token ? std::optional<std::string_view>(*gh_token) : std::nullopt;
  std::optional<std::string_view> glt = gl_token ? std::optional<std::string_view>(*gl_token) : std::nullopt;

  std::vector<ReleaseSummary> out;

  if (src.kind == "github" || src.kind == "codeberg" || src.kind == "forgejo") {
    if (!src.repo || !is_valid_repo_slug(*src.repo, false)) {
      return std::unexpected("invalid repository slug");
    }
    std::string api_url;
    if (src.kind == "github") {
      api_url = "https://api.github.com/repos/" + *src.repo + "/releases?per_page=50";
    } else {
      std::string base = (src.url && !src.url->empty()) ? *src.url : "https://codeberg.org";
      while (!base.empty() && base.back() == '/') base.pop_back();
      api_url = base + "/api/v1/repos/" + *src.repo + "/releases?limit=30";
    }
    auto fetched = client.get_bytes(
        api_url, std::nullopt,
        src.kind == "github" ? ght : std::nullopt,
        src.kind == "github" ? std::optional<std::string_view>("application/vnd.github+json") : std::nullopt,
        kMaxMetadataBytes);
    if (!fetched) return std::unexpected(fetched.error());
    std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
    auto json = Json::parse(sv);
    if (!json) return std::unexpected("failed parsing releases JSON");

    for (const auto& rel : parse_gh_releases(*json)) {
      if (rel.draft) continue;
      if (src.tag_prefix && !src.tag_prefix->empty() && !rel.tag_name.starts_with(*src.tag_prefix)) continue;
      std::vector<ReleaseAssetCandidate> appimages;
      for (const auto& a : rel.assets) {
        if (to_lower_ascii(a.name).ends_with(".appimage")) appimages.push_back(a);
      }
      auto idx = pick_best_asset_index(appimages, glob, arch);
      if (!idx) continue;
      const auto& chosen = appimages[*idx];
      std::string verif = infer_verification_badge(chosen, rel.assets, arch);
      out.push_back(ReleaseSummary{
          .tag = rel.tag_name,
          .published_at = rel.published_at,
          .prerelease = rel.prerelease,
          .asset_name = chosen.name,
          .size = chosen.size,
          .verification = std::move(verif),
          .page_url = rel.html_url,
      });
      if (out.size() >= limit) break;
    }
    return out;
  }

  if (src.kind == "gitlab") {
    if (!src.repo || !is_valid_repo_slug(*src.repo, true)) {
      return std::unexpected("invalid GitLab repository slug");
    }
    std::string base = (src.url && !src.url->empty()) ? *src.url : "https://gitlab.com";
    while (!base.empty() && base.back() == '/') base.pop_back();
    std::string gl_host = url_host_lower(base);
    std::optional<std::string_view> scoped_gl_token =
        (gl_host == "gitlab.com") ? glt : std::nullopt;
    std::string encoded;
    for (char c : *src.repo) {
      if (c == '/') encoded += "%2F";
      else encoded.push_back(c);
    }
    std::string api_url = base + "/api/v4/projects/" + encoded + "/releases?per_page=30";
    auto fetched = client.get_bytes(api_url, std::nullopt, std::nullopt, std::nullopt,
                                    kMaxMetadataBytes, false, scoped_gl_token,
                                    std::optional<std::string_view>("gitlab.com"));
    if (!fetched) return std::unexpected(fetched.error());
    std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
    auto json = Json::parse(sv);
    if (!json || !json->is_array()) return std::unexpected("failed parsing GitLab releases JSON");
    for (const auto& rel : json->as_array()) {
      auto tag = rel.get_string("tag_name");
      if (!tag) continue;
      bool upcoming = rel.get_bool("upcoming_release").value_or(false);
      if (src.tag_prefix && !src.tag_prefix->empty() && !tag->starts_with(*src.tag_prefix)) continue;
      const Json* assets = rel.find("assets");
      const Json* links = (assets && assets->is_object()) ? assets->find("links") : nullptr;
      if (!links || !links->is_array()) continue;
      std::vector<ReleaseAssetCandidate> all_links;
      std::vector<ReleaseAssetCandidate> cands;
      for (const auto& l : links->as_array()) {
        auto name = l.get_string("name");
        auto direct = l.get_string("direct_asset_url");
        auto url = direct ? direct : l.get_string("url");
        if (!name || !url) continue;
        ReleaseAssetCandidate cand{.name = *name, .url = *url};
        all_links.push_back(cand);
        if (to_lower_ascii(*name).ends_with(".appimage") || to_lower_ascii(*url).ends_with(".appimage")) {
          cands.push_back(std::move(cand));
        }
      }
      auto idx = pick_best_asset_index(cands, glob, arch);
      if (!idx) continue;
      std::optional<std::string> page_url;
      if (const Json* lks = rel.find("_links"); lks && lks->is_object()) {
        if (auto su = lks->get_string("self"); su && su->starts_with("https://")) page_url = *su;
      }
      std::string verif = infer_verification_badge(cands[*idx], all_links, arch);
      out.push_back(ReleaseSummary{
          .tag = *tag,
          .published_at = rel.get_string("released_at"),
          .prerelease = upcoming,
          .asset_name = cands[*idx].name,
          .size = std::nullopt,
          .verification = std::move(verif),
          .page_url = std::move(page_url),
      });
      if (out.size() >= limit) break;
    }
    return out;
  }

  return std::unexpected("version history is only available for GitHub, GitLab, Codeberg, and Forgejo sources");
}

std::expected<ElectronYmlRelease, std::string> probe_electron_yml_url(
    std::string_view base_url,
    AppImageArch target_arch) {
  std::string base = trim_ascii(base_url);
  if (!base.starts_with("https://")) return std::unexpected("electron-yml URL must use https://");
  std::vector<std::string> urls;
  if (url_path_ends_with_yml(base)) {
    urls.push_back(base);
  } else {
    while (!base.empty() && base.back() == '/') base.pop_back();
    for (std::string_view name : electron_yml_names_for_arch(target_arch)) {
      urls.push_back(base + "/" + std::string(name));
    }
  }
  HttpClient client;
  std::string last_err = "no valid electron-yml manifest found";
  for (const auto& u : urls) {
    auto fetched = client.get_bytes(u, std::nullopt, std::nullopt, std::nullopt, kMaxMetadataBytes);
    if (!fetched || fetched->not_modified) {
      if (!fetched) last_err = fetched.error();
      continue;
    }
    std::string_view sv(reinterpret_cast<const char*>(fetched->body.data()), fetched->body.size());
    auto parsed = parse_electron_latest_yml(sv, zsync_base_url(u, fetched->final_url), std::nullopt, target_arch);
    if (parsed) return *parsed;
    last_err = parsed.error();
  }
  return std::unexpected(last_err);
}

} // namespace capsule
