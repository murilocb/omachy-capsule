#include "extract.hpp"
#include "paths.hpp"
#include "squashfs.hpp"
#include "updater.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace capsule {

namespace {

constexpr size_t kMaxDesktopBytes = 256 * 1024;
constexpr size_t kMaxUpdateYmlBytes = 64 * 1024;
constexpr size_t kMaxAppstreamFiles = 8;

bool is_appstream_filename(std::string_view name) {
  std::string low = to_lower_ascii(name);
  return low.ends_with(".metainfo.xml") || low.ends_with(".appdata.xml");
}

void sort_appstream_candidates(std::vector<std::string>& paths, std::optional<std::string_view> desktop_fname) {
  std::string stem;
  if (desktop_fname) {
    stem = to_lower_ascii(fs::path(*desktop_fname).stem().string());
  }
  std::sort(paths.begin(), paths.end(), [&](const std::string& a, const std::string& b) {
    if (!stem.empty()) {
      bool am = to_lower_ascii(fs::path(a).filename().string()).find(stem) != std::string::npos;
      bool bm = to_lower_ascii(fs::path(b).filename().string()).find(stem) != std::string::npos;
      if (am != bm) return am;
    }
    return a < b;
  });
}

std::optional<SuggestedSource> extract_url_repo(std::string_view raw, std::string origin) {
  std::string s = trim_ascii(raw);
  std::string low = to_lower_ascii(s);
  for (auto [prefix, kind] : std::vector<std::pair<std::string_view, std::string_view>>{
           {"https://github.com/", "github"},
           {"https://www.github.com/", "github"},
           {"https://gitlab.com/", "gitlab"},
           {"https://www.gitlab.com/", "gitlab"},
           {"https://codeberg.org/", "codeberg"},
       }) {
    if (!low.starts_with(prefix)) continue;
    std::string_view rest = std::string_view(s).substr(prefix.size());
    size_t q = rest.find_first_of("?#");
    if (q != std::string_view::npos) rest = rest.substr(0, q);
    if (kind == "gitlab") {
      size_t dash = rest.find("/-/");
      if (dash != std::string_view::npos) rest = rest.substr(0, dash);
      std::vector<std::string> segs;
      size_t idx = 0;
      while (idx < rest.size()) {
        while (idx < rest.size() && rest[idx] == '/') ++idx;
        size_t st = idx;
        while (idx < rest.size() && rest[idx] != '/') ++idx;
        if (idx > st) segs.emplace_back(rest.substr(st, idx - st));
      }
      while (segs.size() > 2) {
        std::string tail = to_lower_ascii(segs.back());
        if (tail == "releases" || tail == "issues" || tail == "merge_requests" ||
            tail == "tags" || tail == "packages" || tail == "wikis" ||
            tail == "commits" || tail == "tree" || tail == "blob") {
          segs.pop_back();
        } else {
          break;
        }
      }
      if (segs.size() >= 2) {
        if (segs.back().ends_with(".git")) segs.back().resize(segs.back().size() - 4);
        std::string slug;
        for (size_t k = 0; k < segs.size(); ++k) {
          if (k > 0) slug.push_back('/');
          slug += segs[k];
        }
        if (is_valid_repo_slug(slug, true)) {
          return SuggestedSource{
              .kind = std::string(kind),
              .repo = std::move(slug),
              .origin = std::move(origin),
          };
        }
      }
      continue;
    }
    size_t s1 = rest.find('/');
    if (s1 == std::string_view::npos || s1 == 0) continue;
    std::string_view owner = rest.substr(0, s1);
    std::string_view rem = rest.substr(s1 + 1);
    size_t s2 = rem.find('/');
    std::string repo(s2 == std::string_view::npos ? rem : rem.substr(0, s2));
    if (repo.ends_with(".git")) repo.resize(repo.size() - 4);
    std::string slug = std::string(owner) + "/" + repo;
    if (!repo.empty() && is_valid_repo_slug(slug, false)) {
      return SuggestedSource{
          .kind = std::string(kind),
          .repo = std::move(slug),
          .origin = std::move(origin),
      };
    }
  }
  return std::nullopt;
}

std::optional<SuggestedSource> parse_rdns_repo(std::string_view id, std::string origin) {
  std::string clean = trim_ascii(id);
  if (to_lower_ascii(clean).ends_with(".desktop")) clean.resize(clean.size() - 8);
  std::string low = to_lower_ascii(clean);
  for (auto [prefix, kind] : std::vector<std::pair<std::string_view, std::string_view>>{
           {"io.github.", "github"},
           {"org.codeberg.", "codeberg"},
           {"com.gitlab.", "gitlab"},
       }) {
    if (!low.starts_with(prefix)) continue;
    std::string_view rest = std::string_view(clean).substr(prefix.size());
    size_t dot = rest.find('.');
    if (dot != std::string_view::npos && dot > 0 && dot + 1 < rest.size()) {
      std::string owner(rest.substr(0, dot));
      std::string repo(rest.substr(dot + 1));
      if (repo.find('.') == std::string::npos) {
        std::string slug = owner + "/" + repo;
        if (is_valid_repo_slug(slug, false)) {
          return SuggestedSource{
              .kind = std::string(kind),
              .repo = std::move(slug),
              .origin = std::move(origin),
          };
        }
      }
    }
  }
  return std::nullopt;
}

std::optional<std::string> xml_attr_value(std::string_view attrs, std::string_view name) {
  std::string low = to_lower_ascii(attrs);
  std::string target = to_lower_ascii(name);
  size_t pos = 0;
  while (pos < low.size()) {
    size_t hit = low.find(target, pos);
    if (hit == std::string::npos) return std::nullopt;
    bool left_ok = hit == 0 || std::isspace(static_cast<unsigned char>(low[hit - 1]));
    size_t i = hit + target.size();
    while (i < attrs.size() && std::isspace(static_cast<unsigned char>(attrs[i]))) ++i;
    if (left_ok && i < attrs.size() && attrs[i] == '=') {
      ++i;
      while (i < attrs.size() && std::isspace(static_cast<unsigned char>(attrs[i]))) ++i;
      if (i < attrs.size() && (attrs[i] == '"' || attrs[i] == '\'')) {
        char q = attrs[i++];
        size_t end = attrs.find(q, i);
        if (end != std::string_view::npos) return trim_ascii(attrs.substr(i, end - i));
      }
    }
    pos = hit + target.size();
  }
  return std::nullopt;
}

std::expected<std::vector<uint8_t>, std::string> read_bounded_file(const fs::path& p, size_t cap) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return std::unexpected("failed to open " + p.string());
  std::vector<uint8_t> buf;
  std::vector<uint8_t> chunk(16 * 1024);
  while (in) {
    in.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
    std::streamsize n = in.gcount();
    if (n <= 0) break;
    if (buf.size() + static_cast<size_t>(n) > cap) return std::unexpected("file exceeded read cap");
    buf.insert(buf.end(), chunk.begin(), chunk.begin() + n);
  }
  return buf;
}

bool run_process_with_timeout(const std::vector<std::string>& argv, int timeout_secs) {
  if (argv.empty()) return false;
  std::vector<char*> cargv;
  cargv.reserve(argv.size() + 1);
  for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
  cargv.push_back(nullptr);

  pid_t pid = ::fork();
  if (pid < 0) return false;
  if (pid == 0) {
    rlimit fsize_lim{16ULL * 1024ULL * 1024ULL, 16ULL * 1024ULL * 1024ULL};
    (void)::setrlimit(RLIMIT_FSIZE, &fsize_lim);
    int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDOUT_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > 2) ::close(devnull);
    }
    ::execv(cargv[0], cargv.data());
    ::_exit(127);
  }

  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_secs);
  while (true) {
    int status = 0;
    pid_t res = ::waitpid(pid, &status, WNOHANG);
    if (res == pid) {
      return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
    if (res < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      ::kill(pid, SIGKILL);
      while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
}

std::string strip_icon_ext(std::string_view name) {
  std::string fname = fs::path(name).filename().string();
  std::string low = to_lower_ascii(fname);
  for (std::string_view ext : {".png", ".svg", ".xpm", ".ico"}) {
    if (low.size() > ext.size() && low.ends_with(ext)) {
      fname.resize(fname.size() - ext.size());
      break;
    }
  }
  return fname;
}

void remove_extracted_temp_dir(const fs::path& dir) {
  std::error_code ec;
  auto chmod_dirs = [](auto&& self, const fs::path& cur, int depth) -> void {
    if (depth > 16) return;
    std::error_code lec;
    auto st = fs::symlink_status(cur, lec);
    if (lec || fs::is_symlink(st) || !fs::is_directory(st)) return;
    (void)::chmod(cur.c_str(), 0700);
    for (const auto& e : fs::directory_iterator(cur, lec)) {
      auto est = fs::symlink_status(e.path(), lec);
      if (!lec && !fs::is_symlink(est) && fs::is_directory(est)) {
        self(self, e.path(), depth + 1);
      }
    }
  };
  chmod_dirs(chmod_dirs, dir, 0);
  fs::remove_all(dir, ec);
}

ExtractedAppImage make_synthetic_fallback(const fs::path& path,
                                          const ElfInspection& inspection,
                                          std::vector<std::string> warnings) {
  std::string name = friendly_name_from_filename(path);
  std::string slug = slugify(name);
  ExtractedAppImage out;
  out.inspection = inspection;
  out.desktop = DesktopFile::synthetic(name, slug);
  out.synthetic_fallback = true;
  out.suggested_source = detect_suggested_source(out.desktop, std::nullopt, inspection.parsed_upd_info);
  out.warnings = std::move(warnings);
  return out;
}

std::expected<ExtractedAppImage, std::string>
extract_squashfs_in_process(const fs::path& path, uint64_t offset, const ElfInspection& insp) {
  auto sq = SquashfsReader::open(path, offset);
  if (!sq) return std::unexpected(sq.error());

  auto root_entries = sq->list_root();
  if (!root_entries) return std::unexpected(root_entries.error());

  std::vector<std::string> desktop_cands;
  std::vector<std::string> root_icons;
  bool has_diricon = false;

  for (const auto& e : *root_entries) {
    std::string low = to_lower_ascii(e.name);
    if (low.ends_with(".desktop")) {
      desktop_cands.push_back("/" + e.name);
    } else if (e.name == ".DirIcon") {
      has_diricon = true;
    } else if (low.ends_with(".svg") || low.ends_with(".png")) {
      root_icons.push_back("/" + e.name);
    }
  }
  std::sort(desktop_cands.begin(), desktop_cands.end());
  std::sort(root_icons.begin(), root_icons.end());

  // Also gather nested usr/share/applications/*.desktop if present
  for (std::string_view dir : {"/usr/share/applications", "/share/applications"}) {
    if (auto entries = sq->list_dir(dir); entries) {
      std::vector<std::string> nested;
      for (const auto& e : *entries) {
        if (to_lower_ascii(e.name).ends_with(".desktop")) {
          nested.push_back(std::string(dir) + "/" + e.name);
        }
      }
      std::sort(nested.begin(), nested.end());
      desktop_cands.insert(desktop_cands.end(), nested.begin(), nested.end());
    }
  }

  std::vector<std::string> warnings;
  std::optional<DesktopFile> chosen_df;
  std::optional<std::string> chosen_fname;

  for (const auto& cand : desktop_cands) {
    auto bytes = sq->read_file(cand, kMaxDesktopBytes);
    if (!bytes) {
      warnings.push_back("skipped desktop candidate " + cand + ": " + bytes.error());
      continue;
    }
    std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    auto df = DesktopFile::parse(text);
    if (df) {
      chosen_df = std::move(*df);
      chosen_fname = fs::path(cand).filename().string();
      break;
    } else {
      warnings.push_back("invalid desktop file " + cand + ": " + df.error());
    }
  }

  bool synthetic = false;
  if (!chosen_df) {
    std::string name = friendly_name_from_filename(path);
    chosen_df = DesktopFile::synthetic(name, slugify(name));
    synthetic = true;
    warnings.push_back("no valid .desktop found in SquashFS; generated synthetic entry");
  }

  // Ordered icon candidate list
  std::vector<std::string> icon_cands;
  if (has_diricon) icon_cands.push_back("/.DirIcon");
  if (auto icon_key = chosen_df->get("Icon"); icon_key && !trim_ascii(*icon_key).empty()) {
    std::string key = trim_ascii(*icon_key);
    if (key.find('/') != std::string::npos) {
      icon_cands.push_back(key.front() == '/' ? key : ("/" + key));
    }
    std::string base = strip_icon_ext(key);
    if (base.empty()) base = key;
    for (std::string_view ext : {"svg", "png"}) {
      icon_cands.push_back("/" + base + "." + std::string(ext));
      if (key.find('/') == std::string::npos) {
        icon_cands.push_back("/" + key + "." + std::string(ext));
      }
    }
    static constexpr std::string_view kIconDirs[] = {
        "/usr/share/icons/hicolor/scalable/apps",
        "/usr/share/icons/hicolor/512x512/apps",
        "/usr/share/icons/hicolor/256x256/apps",
        "/usr/share/icons/hicolor/128x128/apps",
        "/usr/share/icons/hicolor/64x64/apps",
        "/share/icons/hicolor/scalable/apps",
        "/share/icons/hicolor/256x256/apps",
        "/usr/share/pixmaps",
    };
    for (auto d : kIconDirs) {
      for (std::string_view ext : {"svg", "png"}) {
        icon_cands.push_back(std::string(d) + "/" + base + "." + std::string(ext));
      }
    }
  }
  icon_cands.insert(icon_cands.end(), root_icons.begin(), root_icons.end());

  std::optional<SanitizedIcon> chosen_icon;
  uint64_t best_score = 0;
  std::vector<std::string> seen_icons;
  for (const auto& cand : icon_cands) {
    if (std::find(seen_icons.begin(), seen_icons.end(), cand) != seen_icons.end()) continue;
    seen_icons.push_back(cand);
    auto bytes = sq->read_file(cand, kMaxPngBytes);
    if (!bytes) continue;
    auto san = sanitize_icon(*bytes);
    if (san) {
      uint64_t score = icon_quality_score(*san);
      if (!chosen_icon || score > best_score) {
        best_score = score;
        chosen_icon = std::move(*san);
        // Stop immediately on SVG or >= 256x256 PNG (plenty sharp for any HiDPI scale)
        if (score >= 256ULL * 256ULL) break;
      }
    } else {
      warnings.push_back("rejected icon " + cand + ": " + san.error());
    }
  }

  std::optional<std::string> app_update_yml;
  if (auto yml_bytes = sq->read_file("/resources/app-update.yml", kMaxUpdateYmlBytes); yml_bytes) {
    app_update_yml = std::string(reinterpret_cast<const char*>(yml_bytes->data()), yml_bytes->size());
  }

  std::vector<std::string> metainfo_cands;
  for (std::string_view dir : {"/usr/share/metainfo", "/share/metainfo"}) {
    if (auto entries = sq->list_dir(dir); entries) {
      for (const auto& e : *entries) {
        if (is_appstream_filename(e.name)) {
          metainfo_cands.push_back(std::string(dir) + "/" + e.name);
        }
      }
    }
  }
  sort_appstream_candidates(
      metainfo_cands,
      chosen_fname ? std::optional<std::string_view>(*chosen_fname) : std::nullopt);
  std::vector<std::string> appstream_xmls;
  for (const auto& mc : metainfo_cands) {
    if (appstream_xmls.size() >= kMaxAppstreamFiles) break;
    if (auto bytes = sq->read_file(mc, kMaxDesktopBytes); bytes) {
      appstream_xmls.emplace_back(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    }
  }

  ExtractedAppImage out;
  out.inspection = insp;
  out.desktop = std::move(*chosen_df);
  out.desktop_filename = std::move(chosen_fname);
  out.icon = std::move(chosen_icon);
  out.synthetic_fallback = synthetic;
  out.suggested_source = detect_suggested_source(
      out.desktop,
      out.desktop_filename ? std::optional<std::string_view>(*out.desktop_filename) : std::nullopt,
      insp.parsed_upd_info,
      app_update_yml ? std::optional<std::string_view>(*app_update_yml) : std::nullopt,
      appstream_xmls);
  if (app_update_yml) out.generic_electron_yml_url = parse_generic_electron_yml_url(*app_update_yml);
  out.warnings = std::move(warnings);
  return out;
}

struct ExtractedEntry {
  fs::path entry_path;
  fs::path canonical_path;
};

void collect_extracted_dir(const fs::path& root,
                           const fs::path& dir,
                           std::vector<ExtractedEntry>& desktops,
                           std::vector<ExtractedEntry>& icons,
                           int depth) {
  if (depth > 8) return;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    fs::path p = entry.path();
    auto st = fs::symlink_status(p, ec);
    if (ec) continue;
    if (fs::is_directory(st)) {
      collect_extracted_dir(root, p, desktops, icons, depth + 1);
      continue;
    }
    auto contained = ensure_contained(p, root);
    if (!contained || !fs::is_regular_file(*contained, ec)) continue;
    std::string fname = to_lower_ascii(p.filename().string());
    if (fname.ends_with(".desktop")) desktops.push_back({p, *contained});
    else if (fname == ".diricon" || fname.ends_with(".png") || fname.ends_with(".svg")) {
      icons.push_back({p, *contained});
    }
  }
}

std::optional<ExtractedAppImage> extract_from_temp_dir(const fs::path& appimage_path,
                                                       const fs::path& out_dir,
                                                       const ElfInspection& insp) {
  std::error_code ec;
  if (!fs::is_directory(out_dir, ec)) return std::nullopt;
  fs::path canon_root = fs::canonical(out_dir, ec);
  if (ec) return std::nullopt;

  std::vector<ExtractedEntry> desktops, icons;
  collect_extracted_dir(canon_root, canon_root, desktops, icons, 0);
  std::sort(desktops.begin(), desktops.end(), [&](const ExtractedEntry& a, const ExtractedEntry& b) {
    bool a_root = a.entry_path.parent_path() == canon_root;
    bool b_root = b.entry_path.parent_path() == canon_root;
    if (a_root != b_root) return a_root;
    return a.entry_path.string() < b.entry_path.string();
  });

  std::optional<DesktopFile> df;
  std::optional<std::string> fname;
  for (const auto& d : desktops) {
    if (auto bytes = read_bounded_file(d.canonical_path, kMaxDesktopBytes); bytes) {
      std::string_view sv(reinterpret_cast<const char*>(bytes->data()), bytes->size());
      if (auto parsed = DesktopFile::parse(sv); parsed) {
        df = std::move(*parsed);
        fname = d.entry_path.filename().string();
        break;
      }
    }
  }

  std::string icon_base;
  if (df) {
    if (auto icon_key = df->get("Icon"); icon_key && !trim_ascii(*icon_key).empty()) {
      std::string key = trim_ascii(*icon_key);
      icon_base = to_lower_ascii(strip_icon_ext(key));
      if (icon_base.empty()) icon_base = to_lower_ascii(key);
    }
  }
  auto icon_tier = [&](const ExtractedEntry& e) -> int {
    std::string fn = to_lower_ascii(e.entry_path.filename().string());
    if (fn == ".diricon" && e.entry_path.parent_path() == canon_root) return 0;
    if (!icon_base.empty()) {
      std::string st = to_lower_ascii(strip_icon_ext(e.entry_path.filename().string()));
      if (st == icon_base) return 1;
    }
    if (e.entry_path.parent_path() == canon_root) return 2;
    return 3;
  };
  std::sort(icons.begin(), icons.end(), [&](const ExtractedEntry& a, const ExtractedEntry& b) {
    int ta = icon_tier(a);
    int tb = icon_tier(b);
    if (ta != tb) return ta < tb;
    bool a_svg = to_lower_ascii(a.canonical_path.filename().string()).ends_with(".svg");
    bool b_svg = to_lower_ascii(b.canonical_path.filename().string()).ends_with(".svg");
    if (a_svg != b_svg) return a_svg;
    return a.entry_path.string() < b.entry_path.string();
  });

  std::optional<SanitizedIcon> icon;
  int best_tier = 99;
  uint64_t best_score = 0;
  for (const auto& ic : icons) {
    int tier = icon_tier(ic);
    if (icon && tier > best_tier && best_tier <= 1 && best_score >= 64ULL * 64ULL) break;
    if (auto bytes = read_bounded_file(ic.canonical_path, kMaxPngBytes); bytes) {
      if (auto san = sanitize_icon(*bytes); san) {
        uint64_t score = icon_quality_score(*san);
        bool preferred = !icon || (tier < best_tier) || (tier == best_tier && score > best_score) ||
                         (best_score < 64ULL * 64ULL && score > best_score);
        if (preferred) {
          best_tier = tier;
          best_score = score;
          icon = std::move(*san);
          if (tier <= 1 && score >= 256ULL * 256ULL) break;
        }
      }
    }
  }

  std::optional<std::string> app_update_yml;
  fs::path yml_cand = canon_root / "resources" / "app-update.yml";
  if (auto contained = ensure_contained(yml_cand, canon_root);
      contained && fs::is_regular_file(*contained, ec)) {
    if (auto bytes = read_bounded_file(*contained, kMaxUpdateYmlBytes); bytes) {
      app_update_yml = std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    }
  }

  std::vector<std::string> metainfo_cands;
  for (std::string_view rel_dir : {"usr/share/metainfo", "share/metainfo"}) {
    auto md_contained = ensure_contained(canon_root / rel_dir, canon_root);
    if (!md_contained || !fs::is_directory(*md_contained, ec)) continue;
    for (const auto& entry : fs::directory_iterator(*md_contained, ec)) {
      auto contained = ensure_contained(entry.path(), canon_root);
      if (!contained || !fs::is_regular_file(*contained, ec)) continue;
      if (is_appstream_filename(contained->filename().string())) {
        metainfo_cands.push_back(contained->string());
      }
    }
  }
  sort_appstream_candidates(
      metainfo_cands,
      fname ? std::optional<std::string_view>(*fname) : std::nullopt);
  std::vector<std::string> appstream_xmls;
  for (const auto& mc : metainfo_cands) {
    if (appstream_xmls.size() >= kMaxAppstreamFiles) break;
    if (auto bytes = read_bounded_file(mc, kMaxDesktopBytes); bytes) {
      appstream_xmls.emplace_back(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    }
  }

  ExtractedAppImage out;
  out.inspection = insp;
  if (df) {
    out.desktop = std::move(*df);
    out.desktop_filename = std::move(fname);
    out.synthetic_fallback = false;
  } else {
    std::string name = friendly_name_from_filename(appimage_path);
    out.desktop = DesktopFile::synthetic(name, slugify(name));
    out.synthetic_fallback = true;
  }
  out.icon = std::move(icon);
  out.suggested_source = detect_suggested_source(
      out.desktop,
      out.desktop_filename ? std::optional<std::string_view>(*out.desktop_filename) : std::nullopt,
      insp.parsed_upd_info,
      app_update_yml ? std::optional<std::string_view>(*app_update_yml) : std::nullopt,
      appstream_xmls);
  if (app_update_yml) out.generic_electron_yml_url = parse_generic_electron_yml_url(*app_update_yml);
  return out;
}

std::optional<ExtractedAppImage>
extract_squashfs_via_unsquashfs(const fs::path& path, uint64_t offset, const ElfInspection& insp) {
  auto bwrap = which_in_path("bwrap");
  auto bin = which_in_path("unsquashfs");
  if (!bwrap || !bin) return std::nullopt;

  std::error_code ec;
  fs::path canon = fs::canonical(path, ec);
  if (ec) return std::nullopt;

  fs::path tmp_root = fs::temp_directory_path(ec);
  if (ec) return std::nullopt;
  std::string tmpl = (tmp_root / "capsule-sq-XXXXXX").string();
  char* created = ::mkdtemp(tmpl.data());
  if (!created) return std::nullopt;
  fs::path tmp_dir(created);
  fs::path out_dir = tmp_dir / "sq";

  std::vector<std::string> argv = {
      bwrap->string(),
      "--unshare-all", "--die-with-parent", "--new-session", "--cap-drop", "ALL",
      "--ro-bind", "/usr", "/usr",
      "--ro-bind", "/lib", "/lib",
  };
  if (fs::exists("/lib64", ec)) argv.insert(argv.end(), {"--ro-bind", "/lib64", "/lib64"});
  if (fs::exists("/bin", ec)) argv.insert(argv.end(), {"--ro-bind", "/bin", "/bin"});
  argv.insert(argv.end(), {
      "--ro-bind", canon.string(), "/in.AppImage",
      "--bind", tmp_dir.string(), "/out",
      "--tmpfs", "/tmp",
      "--proc", "/proc",
      "--dev", "/dev",
      "--chdir", "/out",
      "--",
      bin->string(),
      "-f", "-n", "-q", "-no-xattrs",
      "-o", std::to_string(offset),
      "-d", "/out/sq",
      "/in.AppImage",
      "*.desktop",
      "usr/share/applications/*.desktop",
      "share/applications/*.desktop",
      ".DirIcon",
      "*.png",
      "*.svg",
      "usr/share/icons/hicolor/*/apps/*.png",
      "usr/share/icons/hicolor/*/apps/*.svg",
      "usr/share/pixmaps/*.png",
      "usr/share/pixmaps/*.svg",
      "resources/app-update.yml",
      "usr/share/metainfo/*.xml",
      "share/metainfo/*.xml",
  });
  bool ok = run_process_with_timeout(argv, 15);
  std::optional<ExtractedAppImage> res;
  if (fs::is_directory(out_dir, ec)) {
    auto extracted = extract_from_temp_dir(path, out_dir, insp);
    if (extracted && (ok || !extracted->synthetic_fallback || extracted->icon.has_value())) {
      res = std::move(extracted);
    }
  }
  remove_extracted_temp_dir(tmp_dir);
  return res;
}

std::optional<ExtractedAppImage>
extract_dwarfs_sandboxed(const fs::path& path, uint64_t offset, const ElfInspection& insp) {
  auto bwrap = which_in_path("bwrap");
  auto dw = which_in_path("dwarfsextract");
  if (!bwrap || !dw) return std::nullopt;

  std::error_code ec;
  fs::path canon = fs::canonical(path, ec);
  if (ec) return std::nullopt;

  fs::path tmp_root = fs::temp_directory_path(ec);
  if (ec) return std::nullopt;
  std::string tmpl = (tmp_root / "capsule-dw-XXXXXX").string();
  char* created = ::mkdtemp(tmpl.data());
  if (!created) return std::nullopt;
  fs::path tmp_dir(created);

  std::vector<std::string> argv = {
      bwrap->string(),
      "--unshare-all", "--die-with-parent", "--new-session",
      "--cap-drop", "ALL",
      "--ro-bind", "/usr", "/usr",
      "--ro-bind", "/lib", "/lib",
  };
  if (fs::exists("/lib64", ec)) {
    argv.insert(argv.end(), {"--ro-bind", "/lib64", "/lib64"});
  }
  if (fs::exists("/bin", ec)) {
    argv.insert(argv.end(), {"--ro-bind", "/bin", "/bin"});
  }
  argv.insert(argv.end(), {
      "--ro-bind", canon.string(), "/in.AppImage",
      "--bind", tmp_dir.string(), "/out",
      "--tmpfs", "/tmp",
      "--proc", "/proc",
      "--dev", "/dev",
      "--chdir", "/out",
      "--",
      dw->string(),
      "-i", "/in.AppImage",
      "-o", "/out",
      "-O", std::to_string(offset),
      "--pattern", "*.desktop",
      "--pattern", "usr/share/applications/*.desktop",
      "--pattern", "share/applications/*.desktop",
      "--pattern", ".DirIcon",
      "--pattern", "*.png",
      "--pattern", "*.svg",
      "--pattern", "usr/share/icons/hicolor/*/apps/*.png",
      "--pattern", "usr/share/icons/hicolor/*/apps/*.svg",
      "--pattern", "share/icons/hicolor/*/apps/*.png",
      "--pattern", "share/icons/hicolor/*/apps/*.svg",
      "--pattern", "usr/share/pixmaps/*.png",
      "--pattern", "usr/share/pixmaps/*.svg",
      "--pattern", "resources/app-update.yml",
      "--pattern", "usr/share/metainfo/*.xml",
      "--pattern", "share/metainfo/*.xml",
  });

  bool ok = run_process_with_timeout(argv, 15);
  std::optional<ExtractedAppImage> res;
  if (ok) res = extract_from_temp_dir(path, tmp_dir, insp);
  remove_extracted_temp_dir(tmp_dir);
  return res;
}

} // namespace

std::optional<SuggestedSource> parse_app_update_yml(std::string_view content) {
  std::string provider;
  std::string owner;
  std::string repo;
  std::string release_type;

  size_t pos = 0;
  while (pos <= content.size()) {
    size_t nl = content.find('\n', pos);
    std::string_view raw = (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
    if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);
    if (!raw.empty() && raw.front() != ' ' && raw.front() != '\t' && raw.front() != '#') {
      size_t colon = raw.find(':');
      if (colon != std::string_view::npos && colon > 0) {
        std::string key = to_lower_ascii(trim_ascii(raw.substr(0, colon)));
        std::string val = trim_ascii(raw.substr(colon + 1));
        if (!val.empty() && (val.front() == '\'' || val.front() == '"')) {
          char q = val.front();
          size_t end_q = val.find(q, 1);
          val = (end_q != std::string::npos) ? val.substr(1, end_q - 1) : val.substr(1);
        } else {
          size_t hash = val.find('#');
          if (hash != std::string::npos) val.resize(hash);
          val = trim_ascii(val);
        }
        if (key == "provider") provider = to_lower_ascii(val);
        else if (key == "owner") owner = val;
        else if (key == "repo") repo = val;
        else if (key == "releasetype") release_type = to_lower_ascii(val);
      }
    }
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }

  if ((provider == "github" || provider == "gitlab" || provider == "codeberg") &&
      !owner.empty() && !repo.empty()) {
    std::string slug = owner + "/" + repo;
    if (is_valid_repo_slug(slug, provider == "gitlab")) {
      return SuggestedSource{
          .kind = provider,
          .repo = std::move(slug),
          .allow_prereleases = (release_type == "prerelease"),
          .origin = "app_update_yml",
      };
    }
  }
  return std::nullopt;
}

std::optional<std::string> parse_generic_electron_yml_url(std::string_view content) {
  std::string provider;
  std::string url;
  size_t pos = 0;
  while (pos <= content.size()) {
    size_t nl = content.find('\n', pos);
    std::string_view raw = (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
    if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);
    if (!raw.empty() && raw.front() != ' ' && raw.front() != '\t' && raw.front() != '#') {
      size_t colon = raw.find(':');
      if (colon != std::string_view::npos && colon > 0) {
        std::string key = to_lower_ascii(trim_ascii(raw.substr(0, colon)));
        std::string val = trim_ascii(raw.substr(colon + 1));
        if (!val.empty() && (val.front() == '\'' || val.front() == '"')) {
          char q = val.front();
          size_t end_q = val.find(q, 1);
          val = (end_q != std::string::npos) ? val.substr(1, end_q - 1) : val.substr(1);
        } else {
          size_t hash = val.find('#');
          if (hash != std::string::npos) val.resize(hash);
          val = trim_ascii(val);
        }
        if (key == "provider") provider = to_lower_ascii(val);
        else if (key == "url") url = val;
      }
    }
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }
  if (provider == "generic" && url.starts_with("https://") && url.find('@') == std::string::npos) {
    return url;
  }
  return std::nullopt;
}

std::optional<SuggestedSource> parse_appstream_source(std::string_view content) {
  std::string low = to_lower_ascii(content);
  std::optional<SuggestedSource> best_url;
  int best_prio = -1;

  size_t pos = 0;
  while (pos < low.size()) {
    size_t open = low.find("<url", pos);
    if (open == std::string::npos) break;
    size_t after_tag = open + 4;
    if (after_tag >= low.size() ||
        !(low[after_tag] == '>' || std::isspace(static_cast<unsigned char>(low[after_tag])))) {
      pos = after_tag;
      continue;
    }
    size_t gt = content.find('>', after_tag);
    if (gt == std::string_view::npos) break;
    size_t close = low.find("</url>", gt + 1);
    if (close == std::string::npos) break;

    std::string_view attrs = content.substr(after_tag, gt - after_tag);
    std::string_view inner = content.substr(gt + 1, close - (gt + 1));
    int prio = 0;
    if (auto t = xml_attr_value(attrs, "type"); t) {
      std::string tl = to_lower_ascii(*t);
      if (tl == "vcs-browser") prio = 3;
      else if (tl == "homepage") prio = 2;
      else if (tl == "bugtracker") prio = 1;
    }
    if (prio > best_prio) {
      if (auto s = extract_url_repo(inner, "appstream"); s) {
        best_url = std::move(*s);
        best_prio = prio;
        if (best_prio == 3) return best_url;
      }
    }
    pos = close + 6;
  }
  if (best_url) return best_url;

  pos = 0;
  while (pos < low.size()) {
    size_t open = low.find("<developer", pos);
    if (open == std::string::npos) break;
    size_t after_tag = open + 10;
    if (after_tag >= low.size() || !std::isspace(static_cast<unsigned char>(low[after_tag]))) {
      pos = after_tag;
      continue;
    }
    size_t gt = content.find('>', after_tag);
    if (gt == std::string_view::npos) break;
    if (auto dev_id = xml_attr_value(content.substr(after_tag, gt - after_tag), "id"); dev_id) {
      if (auto s = parse_rdns_repo(*dev_id, "appstream"); s) return s;
    }
    pos = gt + 1;
  }

  size_t id_open = low.find("<id>");
  if (id_open != std::string::npos) {
    size_t id_close = low.find("</id>", id_open + 4);
    if (id_close != std::string::npos) {
      if (auto s = parse_rdns_repo(content.substr(id_open + 4, id_close - (id_open + 4)), "appstream"); s) {
        return s;
      }
    }
  }
  return std::nullopt;
}

std::optional<SuggestedSource> detect_suggested_source(
    const DesktopFile& desktop,
    std::optional<std::string_view> desktop_filename,
    const std::optional<ParsedUpdInfo>& upd_info,
    std::optional<std::string_view> app_update_yml,
    const std::vector<std::string>& appstream_xmls) {
  auto from_upd = [](const ParsedUpdInfo& p, std::string origin) -> std::optional<SuggestedSource> {
    if (p.transport == "gh-releases-zsync" && p.owner && p.repo) {
      std::string slug = *p.owner + "/" + *p.repo;
      if (!is_valid_repo_slug(slug, false)) return std::nullopt;
      std::optional<std::string> glob = p.filename_glob;
      if (glob && to_lower_ascii(*glob).ends_with(".zsync")) glob->resize(glob->size() - 6);
      bool allow_pre = false;
      std::optional<std::string> tag_prefix;
      if (p.release_tag) {
        std::string tag_low = to_lower_ascii(*p.release_tag);
        if (tag_low == "latest-pre" || tag_low == "latest-all") {
          allow_pre = true;
        } else if (tag_low == "continuous" || tag_low == "nightly") {
          allow_pre = true;
          tag_prefix = *p.release_tag;
        }
      }
      return SuggestedSource{
          .kind = "github",
          .repo = std::move(slug),
          .filename_glob = std::move(glob),
          .tag_prefix = std::move(tag_prefix),
          .allow_prereleases = allow_pre,
          .origin = std::move(origin),
      };
    }
    if (p.transport == "zsync" && p.zsync_url && p.zsync_url->starts_with("https://")) {
      return SuggestedSource{
          .kind = "zsync",
          .url = *p.zsync_url,
          .origin = std::move(origin),
      };
    }
    return std::nullopt;
  };

  if (upd_info) {
    if (auto s = from_upd(*upd_info, "upd_info"); s) return s;
  }

  if (auto desk_upd = desktop.get("X-AppImage-UpdateInformation"); desk_upd) {
    if (auto parsed = parse_upd_info(*desk_upd); parsed) {
      if (auto s = from_upd(*parsed, "desktop_upd_info"); s) return s;
    }
  }

  if (app_update_yml) {
    if (auto s = parse_app_update_yml(*app_update_yml); s) return s;
  }

  for (std::string_view key : {"Homepage", "X-AppImage-Homepage", "URL"}) {
    if (auto val = desktop.get(key); val) {
      if (auto s = extract_url_repo(*val, "desktop_homepage"); s) return s;
    }
  }

  for (const auto& xml : appstream_xmls) {
    if (auto s = parse_appstream_source(xml); s) return s;
  }

  if (auto wm = desktop.get("StartupWMClass"); wm) {
    if (auto s = parse_rdns_repo(*wm, "reverse_dns"); s) return s;
  }
  if (desktop_filename) {
    if (auto s = parse_rdns_repo(*desktop_filename, "reverse_dns"); s) return s;
  }
  if (auto ic = desktop.get("Icon"); ic) {
    if (auto s = parse_rdns_repo(*ic, "reverse_dns"); s) return s;
  }
  return std::nullopt;
}

Json AppImagePreview::to_json() const {
  Json j = Json::object();
  j["file_path"] = file_path;
  j["format"] = std::string(format_to_str(format));
  j["arch"] = std::string(arch_to_str(arch));
  j["file_size"] = file_size;
  j["suggested_id"] = suggested_id;
  j["name"] = name;
  j["version"] = Json::from_optional(version);
  j["comment"] = Json::from_optional(comment);
  j["categories"] = Json::from_optional(categories);
  j["wm_class"] = Json::from_optional(wm_class);
  j["icon_name"] = Json::from_optional(icon_name);
  j["has_icon"] = has_icon;
  j["icon_kind"] = icon_kind ? Json(std::string(icon_kind_ext(*icon_kind))) : Json(nullptr);
  j["synthetic_fallback"] = synthetic_fallback;
  j["has_embedded_signature"] = has_embedded_signature;
  j["has_embedded_sig_key"] = has_embedded_sig_key;
  j["upd_info"] = Json::from_optional(upd_info);

  if (parsed_upd_info) {
    Json u = Json::object();
    u["raw"] = parsed_upd_info->raw;
    u["transport"] = parsed_upd_info->transport;
    u["owner"] = Json::from_optional(parsed_upd_info->owner);
    u["repo"] = Json::from_optional(parsed_upd_info->repo);
    u["release_tag"] = Json::from_optional(parsed_upd_info->release_tag);
    u["filename_glob"] = Json::from_optional(parsed_upd_info->filename_glob);
    u["zsync_url"] = Json::from_optional(parsed_upd_info->zsync_url);
    j["parsed_upd_info"] = std::move(u);
  } else {
    j["parsed_upd_info"] = nullptr;
  }

  if (suggested_source) {
    Json ss = Json::object();
    ss["kind"] = suggested_source->kind;
    ss["repo"] = Json::from_optional(suggested_source->repo);
    ss["url"] = Json::from_optional(suggested_source->url);
    ss["filename_glob"] = Json::from_optional(suggested_source->filename_glob);
    ss["tag_prefix"] = Json::from_optional(suggested_source->tag_prefix);
    ss["allow_prereleases"] = suggested_source->allow_prereleases;
    ss["origin"] = suggested_source->origin;
    j["suggested_source"] = std::move(ss);
  } else {
    j["suggested_source"] = nullptr;
  }

  Json w = Json::array();
  for (const auto& s : warnings) w.push_back(s);
  j["warnings"] = std::move(w);
  return j;
}

AppImagePreview ExtractedAppImage::to_preview(const fs::path& path) const {
  AppImagePreview p;
  p.file_path = path.string();
  p.format = inspection.format;
  p.arch = inspection.arch;
  p.file_size = inspection.file_size;

  std::string fallback_name = friendly_name_from_filename(path);
  auto dn = desktop.get("Name");
  p.name = (dn && !trim_ascii(*dn).empty()) ? std::string(*dn) : fallback_name;

  if (desktop_filename && desktop_filename->ends_with(".desktop")) {
    std::string stem = desktop_filename->substr(0, desktop_filename->size() - 8);
    std::string sl = slugify(stem);
    p.suggested_id = (!sl.empty() && sl != "app") ? sl : slugify(p.name);
  } else {
    p.suggested_id = slugify(p.name);
  }

  auto ver = desktop.get("X-AppImage-Version");
  if (!ver) {
    ver = desktop.get("Version");
    if (ver == "1.0" || ver == "1.1" || ver == "1.5") ver.reset();
  }
  if (ver && !ver->empty()) p.version = std::string(*ver);
  if (auto c = desktop.get("Comment")) p.comment = std::string(*c);
  if (auto c = desktop.get("Categories")) p.categories = std::string(*c);
  if (auto c = desktop.get("StartupWMClass")) p.wm_class = std::string(*c);
  if (auto c = desktop.get("Icon")) p.icon_name = std::string(*c);

  p.has_icon = icon.has_value();
  if (icon) p.icon_kind = icon->kind;
  p.synthetic_fallback = synthetic_fallback;
  p.has_embedded_signature = inspection.has_embedded_signature;
  p.has_embedded_sig_key = inspection.has_embedded_sig_key;
  p.upd_info = inspection.upd_info;
  p.parsed_upd_info = inspection.parsed_upd_info;
  p.suggested_source = suggested_source;
  p.warnings = warnings;
  return p;
}

std::expected<ExtractedAppImage, std::string> extract_metadata(const fs::path& path) {
  auto insp = inspect_appimage(path);
  if (!insp) return std::unexpected(insp.error());
  if (!format_is_valid(insp->format)) {
    return std::unexpected(path.string() + " is not a recognized AppImage (format: " +
                           std::string(format_to_str(insp->format)) + ")");
  }

  if (format_is_squashfs(insp->format) && insp->payload_offset) {
    if (auto res = extract_squashfs_in_process(path, *insp->payload_offset, *insp); res) {
      return *res;
    } else {
      if (auto fb = extract_squashfs_via_unsquashfs(path, *insp->payload_offset, *insp); fb) {
        return *fb;
      }
      return make_synthetic_fallback(
          path, *insp,
          {"SquashFS extraction fell back to synthetic entry: " + res.error()});
    }
  }

  if (format_is_dwarfs(insp->format) && insp->payload_offset) {
    if (auto res = extract_dwarfs_sandboxed(path, *insp->payload_offset, *insp); res) {
      return *res;
    }
    return make_synthetic_fallback(
        path, *insp,
        {"DwarFS AppImage: dwarfsextract/bwrap not installed; using synthetic desktop entry"});
  }

  return make_synthetic_fallback(
      path, *insp, {"Type 1 or unsupported payload: using synthetic desktop entry"});
}

} // namespace capsule
