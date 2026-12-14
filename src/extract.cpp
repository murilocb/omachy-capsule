#include "extract.hpp"
#include "paths.hpp"
#include "squashfs.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace capsule {

namespace {

constexpr size_t kMaxDesktopBytes = 256 * 1024;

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
    if (res < 0) return false;
    if (std::chrono::steady_clock::now() >= deadline) {
      ::kill(pid, SIGKILL);
      ::waitpid(pid, &status, 0);
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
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
    std::string base = fs::path(key).stem().string();
    if (base.empty()) base = key;
    for (std::string_view ext : {"svg", "png"}) {
      icon_cands.push_back("/" + base + "." + std::string(ext));
      icon_cands.push_back("/" + key + "." + std::string(ext));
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

  ExtractedAppImage out;
  out.inspection = insp;
  out.desktop = std::move(*chosen_df);
  out.desktop_filename = std::move(chosen_fname);
  out.icon = std::move(chosen_icon);
  out.synthetic_fallback = synthetic;
  out.suggested_source = detect_suggested_source(
      out.desktop,
      out.desktop_filename ? std::optional<std::string_view>(*out.desktop_filename) : std::nullopt,
      insp.parsed_upd_info);
  out.warnings = std::move(warnings);
  return out;
}

void collect_extracted_dir(const fs::path& root,
                           const fs::path& dir,
                           std::vector<fs::path>& desktops,
                           std::vector<fs::path>& icons,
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
    if (fname.ends_with(".desktop")) desktops.push_back(*contained);
    else if (fname == ".diricon" || fname.ends_with(".png") || fname.ends_with(".svg")) {
      icons.push_back(*contained);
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

  std::vector<fs::path> desktops, icons;
  collect_extracted_dir(canon_root, canon_root, desktops, icons, 0);
  std::sort(desktops.begin(), desktops.end());
  std::sort(icons.begin(), icons.end(), [](const fs::path& a, const fs::path& b) {
    bool a_svg = to_lower_ascii(a.filename().string()).ends_with(".svg");
    bool b_svg = to_lower_ascii(b.filename().string()).ends_with(".svg");
    if (a_svg != b_svg) return a_svg;
    return a.string() < b.string();
  });

  std::optional<DesktopFile> df;
  std::optional<std::string> fname;
  for (const auto& d : desktops) {
    if (auto bytes = read_bounded_file(d, kMaxDesktopBytes); bytes) {
      std::string_view sv(reinterpret_cast<const char*>(bytes->data()), bytes->size());
      if (auto parsed = DesktopFile::parse(sv); parsed) {
        df = std::move(*parsed);
        fname = d.filename().string();
        break;
      }
    }
  }

  std::optional<SanitizedIcon> icon;
  uint64_t best_score = 0;
  for (const auto& ic : icons) {
    if (auto bytes = read_bounded_file(ic, kMaxPngBytes); bytes) {
      if (auto san = sanitize_icon(*bytes); san) {
        uint64_t score = icon_quality_score(*san);
        if (!icon || score > best_score) {
          best_score = score;
          icon = std::move(*san);
          if (score >= 256ULL * 256ULL) break;
        }
      }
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
      insp.parsed_upd_info);
  return out;
}

std::optional<ExtractedAppImage>
extract_squashfs_via_unsquashfs(const fs::path& path, uint64_t offset, const ElfInspection& insp) {
  auto bin = which_in_path("unsquashfs");
  if (!bin) return std::nullopt;

  std::string tmpl = (fs::temp_directory_path() / "capsule-sq-XXXXXX").string();
  char* created = ::mkdtemp(tmpl.data());
  if (!created) return std::nullopt;
  fs::path tmp_dir(created);
  fs::path out_dir = tmp_dir / "sq";

  std::vector<std::string> argv = {
      bin->string(),
      "-f", "-n", "-q", "-no-xattrs",
      "-o", std::to_string(offset),
      "-d", out_dir.string(),
      path.string(),
      "-wildcards",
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
  };
  run_process_with_timeout(argv, 15);
  auto res = extract_from_temp_dir(path, out_dir, insp);
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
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

  std::string tmpl = (fs::temp_directory_path() / "capsule-dw-XXXXXX").string();
  char* created = ::mkdtemp(tmpl.data());
  if (!created) return std::nullopt;
  fs::path tmp_dir(created);

  std::vector<std::string> argv = {
      bwrap->string(),
      "--unshare-all", "--die-with-parent", "--new-session",
      "--ro-bind", "/usr", "/usr",
      "--ro-bind", "/lib", "/lib",
  };
  if (fs::exists("/lib64", ec)) {
    argv.insert(argv.end(), {"--ro-bind", "/lib64", "/lib64"});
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
      "--pattern", ".DirIcon",
      "--pattern", "*.png",
      "--pattern", "*.svg",
  });

  bool ok = run_process_with_timeout(argv, 15);
  std::optional<ExtractedAppImage> res;
  if (ok) res = extract_from_temp_dir(path, tmp_dir, insp);
  fs::remove_all(tmp_dir, ec);
  return res;
}

} // namespace

std::optional<SuggestedSource> detect_suggested_source(
    const DesktopFile& desktop,
    std::optional<std::string_view> desktop_filename,
    const std::optional<ParsedUpdInfo>& upd_info) {
  auto from_upd = [](const ParsedUpdInfo& p, std::string origin) -> std::optional<SuggestedSource> {
    if (p.transport == "gh-releases-zsync" && p.owner && p.repo) {
      std::optional<std::string> glob = p.filename_glob;
      if (glob && glob->ends_with(".zsync")) glob->resize(glob->size() - 6);
      return SuggestedSource{
          .kind = "github",
          .repo = *p.owner + "/" + *p.repo,
          .filename_glob = glob,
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

  // Check Homepage / URL / X-AppImage-Homepage pointing to GitHub/GitLab/Codeberg
  auto extract_url_repo = [](std::string_view raw) -> std::optional<SuggestedSource> {
    std::string s = trim_ascii(raw);
    std::string low = to_lower_ascii(s);
    for (auto [prefix, kind] : std::vector<std::pair<std::string_view, std::string_view>>{
             {"https://github.com/", "github"},
             {"https://www.github.com/", "github"},
             {"https://gitlab.com/", "gitlab"},
             {"https://codeberg.org/", "codeberg"},
         }) {
      if (!low.starts_with(prefix)) continue;
      std::string_view rest = std::string_view(s).substr(prefix.size());
      size_t q = rest.find_first_of("?#");
      if (q != std::string_view::npos) rest = rest.substr(0, q);
      size_t s1 = rest.find('/');
      if (s1 == std::string_view::npos || s1 == 0) continue;
      std::string_view owner = rest.substr(0, s1);
      std::string_view rem = rest.substr(s1 + 1);
      size_t s2 = rem.find('/');
      std::string repo(s2 == std::string_view::npos ? rem : rem.substr(0, s2));
      if (repo.ends_with(".git")) repo.resize(repo.size() - 4);
      if (!repo.empty()) {
        return SuggestedSource{
            .kind = std::string(kind),
            .repo = std::string(owner) + "/" + repo,
            .origin = "desktop_homepage",
        };
      }
    }
    return std::nullopt;
  };

  for (std::string_view key : {"Homepage", "X-AppImage-Homepage", "URL"}) {
    if (auto val = desktop.get(key); val) {
      if (auto s = extract_url_repo(*val); s) return s;
    }
  }

  // Reverse-DNS StartupWMClass or desktop filename (e.g. io.github.benjamimgois.goverlay)
  auto parse_rdns = [](std::string_view id) -> std::optional<SuggestedSource> {
    std::string clean = trim_ascii(id);
    if (clean.ends_with(".desktop")) clean.resize(clean.size() - 8);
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
          return SuggestedSource{
              .kind = std::string(kind),
              .repo = owner + "/" + repo,
              .origin = "reverse_dns",
          };
        }
      }
    }
    return std::nullopt;
  };

  if (auto wm = desktop.get("StartupWMClass"); wm) {
    if (auto s = parse_rdns(*wm); s) return s;
  }
  if (desktop_filename) {
    if (auto s = parse_rdns(*desktop_filename); s) return s;
  }
  if (auto ic = desktop.get("Icon"); ic) {
    if (auto s = parse_rdns(*ic); s) return s;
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
