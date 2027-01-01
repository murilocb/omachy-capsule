#include "cli.hpp"
#include "db.hpp"
#include "extract.hpp"
#include "install.hpp"
#include "json.hpp"
#include "launch.hpp"
#include "net.hpp"
#include "procs.hpp"
#include "updater.hpp"
#include "watcher.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <unistd.h>

namespace capsule {

namespace {

void handle_cancel_signal(int) {
  request_net_cancel();
}

struct NetCancelSignalGuard {
  void (*prev_int)(int) = nullptr;
  void (*prev_term)(int) = nullptr;
  NetCancelSignalGuard() {
    clear_net_cancel();
    prev_int = std::signal(SIGINT, handle_cancel_signal);
    prev_term = std::signal(SIGTERM, handle_cancel_signal);
  }
  ~NetCancelSignalGuard() {
    std::signal(SIGINT, prev_int);
    std::signal(SIGTERM, prev_term);
    clear_net_cancel();
  }
};

void print_json_ok(const Json& data) {
  Json env = Json::object();
  env["schema_version"] = kSchemaVersion;
  env["ok"] = true;
  env["data"] = data;
  std::cout << env.dump() << std::endl;
}

void print_help() {
  std::cout << R"(capsule )" << CAPSULE_VERSION << R"( - Fast, secure AppImage manager for Linux and Omarchy

Usage: capsule [--json] <command> [options]

Commands:
  list [--all] [--summary]          List integrated AppImages with live running/update status
  status [--brief]                  Show system and library status counts
  preview <FILE|REPO>               Inspect a local AppImage or GitHub/GitLab/Codeberg repo
  search [QUERY] [--category NAME] [--limit N] [--offset N] [--refresh]
                                    Search the AppImageHub catalog (cached locally)
  run <FILE> [--sandbox] [--no-net] [-- args...]
                                    Try a local AppImage once without integrating it
  integrate <SOURCE> [opts]         Integrate a local .AppImage, https:// URL, or owner/repo
  launch <TARGET> [--new-instance] [--action <ID>] [--delay <SECS>]
                                    Launch app, Desktop Action, or focus its Hyprland window
  quit <TARGET>                     Gracefully stop running processes for an AppImage
  check [TARGET] [--notify] [--auto-update]
                                    Check for updates in parallel with ETag caching
  versions <TARGET> [--limit N]     List recent upstream releases for an integrated app
  update [TARGET | --all] [--version <TAG>] [--verified-only] [--skip-running] [opts]
                                    Download, verify, and atomically update or switch version
  rollback <TARGET>                 Restore previous version backup atomically
  remove <TARGET> [--trash|--delete-file] [--data-dir PATH ... | --clean-data]
                                    Unintegrate app, optionally trashing binary and app data
  inspect-data <TARGET>             Show sandbox and XDG config/cache directories for an app
  extract <TARGET> [--output <DIR>] Extract AppImage contents to a directory without executing it
  doctor [--fix] [--refresh-icons]  Verify and repair .desktop files, icons, symlinks, and orphans
  verify [TARGET | --all]           Verify on-disk SHA-256 integrity and embedded/GPG signatures
  history [TARGET] [--limit N]      Show recent update history and zsync delta savings
  source <TARGET> [--detect | opts] Inspect, auto-detect, or edit update source
  config <TARGET> [opts]            Inspect or edit launch profile, wrapper, autostart, favorite
  set-icon <TARGET> <IMAGE>         Install a sanitized custom PNG/SVG icon for an app
  reset-icon <TARGET>               Restore the embedded icon from the AppImage
  rename <TARGET> [NAME | --reset]  Set a persistent custom display name (or restore default)
  hide <TARGET> / unhide <TARGET>   Hide/show app in desktop launcher (NoDisplay=true)
  cleanup-backups                   Delete saved rollback backups and report freed space
  export [--output <FILE>] [--omit-env]  Export a private JSON library
  import <FILE> [--dry-run] [--merge] [--include-launch] [--install] [--allow-unverified]
                                    Review or restore a library. Launch profiles require explicit opt-in.
  pick-file [--kind appimage|icon|json|dir]
                                    Open native desktop file or folder picker dialog
  sync [--import-legacy [--include-launch] [--allow-unverified]] [--watch]
  settings [opts]                   Inspect or edit global settings
  daemon [status|install|uninstall] [--watch]
                                    Manage systemd --user check timer and folder watcher
  completions <bash|zsh|fish>       Print shell completion script
  register-mime                     Register .AppImage desktop MIME handler
)";
}

std::expected<bool, std::string> parse_bool_flag(std::string_view v) {
  std::string l = to_lower_ascii(trim_ascii(v));
  if (l == "true" || l == "1" || l == "yes" || l == "on") return true;
  if (l == "false" || l == "0" || l == "no" || l == "off") return false;
  return std::unexpected("invalid boolean value: " + std::string(v));
}

std::expected<std::string, std::string> need_val(const std::vector<std::string>& args,
                                                 size_t& i,
                                                 std::string_view flag) {
  if (i + 1 >= args.size()) return std::unexpected("missing value for " + std::string(flag));
  return args[++i];
}

std::expected<UpdateSource, std::string> parse_source_spec(std::string_view app_id,
                                                           std::string_view spec) {
  size_t colon = spec.find(':');
  if (colon == std::string_view::npos) {
    return std::unexpected("invalid --update-source '" + std::string(spec) + "' (expected kind:spec)");
  }
  std::string kind = to_lower_ascii(trim_ascii(spec.substr(0, colon)));
  std::string val = trim_ascii(spec.substr(colon + 1));
  UpdateSource src;
  src.app_id = std::string(app_id);
  src.kind = kind;
  if (kind == "github" || kind == "gitlab" || kind == "codeberg" || kind == "forgejo") {
    if (!is_valid_repo_slug(val, kind == "gitlab")) {
      return std::unexpected("invalid repository '" + val + "' for " + kind);
    }
    src.repo = val;
  } else if (kind == "zsync" || kind == "static" || kind == "electron-yml") {
    if (!val.starts_with("https://")) {
      return std::unexpected("URL for " + kind + " must use https://");
    }
    src.url = val;
  } else {
    return std::unexpected("unsupported source kind '" + kind + "'");
  }
  return src;
}

std::string filename_from_url(std::string_view url) {
  size_t q = url.find('?');
  std::string_view path = (q == std::string_view::npos) ? url : url.substr(0, q);
  size_t slash = path.rfind('/');
  std::string_view base = (slash == std::string_view::npos) ? path : path.substr(slash + 1);
  if (!base.empty() && to_lower_ascii(base).ends_with(".appimage")) return std::string(base);
  return "downloaded.AppImage";
}

} // namespace

std::expected<void, std::string> run_cli(const std::vector<std::string>& raw_args,
                                         const Paths& paths,
                                         bool& out_json_mode) {
  out_json_mode = false;
  std::vector<std::string> args;
  std::vector<std::string> passthrough;
  bool after_dd = false;

  for (size_t i = 0; i < raw_args.size(); ++i) {
    const std::string& a = raw_args[i];
    if (after_dd) {
      passthrough.push_back(a);
      continue;
    }
    if (a == "--") {
      after_dd = true;
      continue;
    }
    if (a == "--json") {
      out_json_mode = true;
      continue;
    }
    args.push_back(a);
  }

  if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") {
    print_help();
    return {};
  }
  if (args[0] == "-V" || args[0] == "--version") {
    std::cout << "capsule " << CAPSULE_VERSION << std::endl;
    return {};
  }

  const std::string& cmd = args[0];
  const bool json = out_json_mode;

  if (cmd == "completions") {
    if (args.size() < 2) return std::unexpected("usage: capsule completions <bash|zsh|fish>");
    std::string sh = to_lower_ascii(args[1]);
    if (sh == "bash") {
      std::cout << R"BASH(_capsule_completions() {
  local cur prev words cword
  cur="${COMP_WORDS[COMP_CWORD]}"
  prev="${COMP_WORDS[COMP_CWORD-1]}"
  local cmds="list status preview search run integrate launch quit check versions update rollback remove inspect-data extract doctor verify history source config set-icon reset-icon rename hide unhide cleanup-backups export import sync settings daemon completions register-mime"
  if [[ ${COMP_CWORD} -eq 1 ]]; then
    COMPREPLY=($(compgen -W "--json --version --help ${cmds}" -- "${cur}"))
    return
  fi
  if [[ ${COMP_CWORD} -eq 2 && "${COMP_WORDS[1]}" == "--json" ]]; then
    COMPREPLY=($(compgen -W "${cmds}" -- "${cur}"))
    return
  fi
  local sub="${COMP_WORDS[1]}"
  [[ "${sub}" == "--json" && ${COMP_CWORD} -ge 2 ]] && sub="${COMP_WORDS[2]}"
  case "${sub}" in
    launch|quit|check|versions|update|rollback|remove|inspect-data|extract|verify|history|source|config|set-icon|reset-icon|rename|hide|unhide)
      if [[ "${cur}" != -* ]]; then
        local ids
        ids="$(capsule list --all 2>/dev/null | awk 'NR==1 && $0 ~ /^No AppImages/ {exit} {print $1}')"
        COMPREPLY=($(compgen -W "${ids}" -- "${cur}"))
        return
      fi
      ;;
    daemon)
      COMPREPLY=($(compgen -W "status install uninstall --watch" -- "${cur}"))
      return
      ;;
    completions)
      COMPREPLY=($(compgen -W "bash zsh fish" -- "${cur}"))
      return
      ;;
  esac
}
complete -F _capsule_completions capsule
)BASH";
      return {};
    }
    if (sh == "zsh") {
      std::cout << R"ZSH(#compdef capsule
_capsule() {
  local -a commands
  commands=(
    'list:List integrated AppImages'
    'status:Show library and system status'
    'preview:Inspect a local AppImage or repository'
    'search:Search AppImageHub catalog'
    'run:Run a local AppImage ephemerally'
    'integrate:Integrate an AppImage or repository'
    'launch:Launch or focus an integrated AppImage'
    'quit:Gracefully stop a running AppImage'
    'check:Check for upstream updates'
    'versions:List recent upstream releases'
    'update:Download, verify, and update an AppImage'
    'rollback:Restore previous backup atomically'
    'remove:Unintegrate an AppImage'
    'inspect-data:List candidate app data folders'
    'extract:Extract AppImage contents safely'
    'doctor:Verify and repair library integrity'
    'verify:Verify on-disk SHA-256 and signatures'
    'history:Show update history and zsync savings'
    'source:Inspect, detect, or edit update source'
    'config:Inspect or edit launch profile'
    'set-icon:Install custom PNG/SVG icon'
    'reset-icon:Restore embedded icon'
    'rename:Set custom display name'
    'hide:Hide app from desktop launcher'
    'unhide:Show app in desktop launcher'
    'cleanup-backups:Delete saved rollback backups'
    'export:Export library JSON'
    'import:Review or restore library JSON'
    'sync:Synchronize AppImages folder'
    'settings:Inspect or edit global settings'
    'daemon:Manage systemd user timer and watcher'
    'completions:Print shell completion script'
    'register-mime:Register .AppImage MIME handler'
  )
  if (( CURRENT == 2 )); then
    _describe 'command' commands
    return
  fi
  case "$words[2]" in
    launch|quit|check|versions|update|rollback|remove|inspect-data|extract|verify|history|source|config|set-icon|reset-icon|rename|hide|unhide)
      local -a ids
      ids=(${(f)"$(capsule list --all 2>/dev/null | awk 'NR==1 && $0 ~ /^No AppImages/ {exit} {print $1}')"})
      _describe 'app' ids
      ;;
    daemon)
      _values 'action' status install uninstall
      ;;
    completions)
      _values 'shell' bash zsh fish
      ;;
  esac
}
if [[ "$funcstack[1]" == "_capsule" ]]; then
  _capsule "$@"
else
  compdef _capsule capsule
fi
)ZSH";
      return {};
    }
    if (sh == "fish") {
      std::cout << R"FISH(function __capsule_apps
  capsule list --all 2>/dev/null | awk 'NR==1 && $0 ~ /^No AppImages/ {exit} {print $1}'
end
set -l __capsule_cmds list status preview search run integrate launch quit check versions update rollback remove inspect-data extract doctor verify history source config set-icon reset-icon rename hide unhide cleanup-backups export import sync settings daemon completions register-mime
complete -c capsule -f -n "not __fish_seen_subcommand_from $__capsule_cmds" -a "$__capsule_cmds"
complete -c capsule -f -n "__fish_seen_subcommand_from launch quit check versions update rollback remove inspect-data extract verify history source config set-icon reset-icon rename hide unhide" -a "(__capsule_apps)"
complete -c capsule -f -n "__fish_seen_subcommand_from daemon" -a "status install uninstall"
complete -c capsule -f -n "__fish_seen_subcommand_from completions" -a "bash zsh fish"
)FISH";
      return {};
    }
    return std::unexpected("unsupported shell '" + sh + "' (expected bash, zsh, or fish)");
  }

  // `pick-file` and `preview` do not require opening the DB
  if (cmd == "pick-file") {
    std::string kind = "appimage";
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--kind") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        kind = *v;
      }
    }
    auto picked = pick_desktop_file(kind);
    if (!picked) return std::unexpected(picked.error());
    if (json) {
      Json o = Json::object();
      o["path"] = Json::from_optional(*picked);
      print_json_ok(o);
    } else if (*picked) {
      std::cout << **picked << "\n";
    }
    return {};
  }

  if (cmd == "preview") {
    if (args.size() < 2) return std::unexpected("usage: capsule preview <FILE|REPO_URL>");
    std::string target = args[1];
    std::optional<std::string> glob, tag_prefix;
    bool prereleases = false;
    for (size_t i = 2; i < args.size(); ++i) {
      const auto& a = args[i];
      if (a == "--glob") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); glob = *v; }
      else if (a == "--tag-prefix") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); tag_prefix = *v; }
      else if (a == "--prereleases") prereleases = true;
    }

    if (auto repo = parse_repo_input(target); repo) {
      auto resolved = resolve_repo_for_install(
          *repo,
          glob ? std::optional<std::string_view>(*glob) : std::nullopt,
          tag_prefix ? std::optional<std::string_view>(*tag_prefix) : std::nullopt,
          prereleases,
          &paths);
      if (!resolved) return std::unexpected(resolved.error());
      if (json) {
        print_json_ok(resolved->to_json());
      } else {
        std::cout << "Repo:       " << resolved->kind << ":" << resolved->repo << "\n"
                  << "Version:    " << resolved->version << "\n"
                  << "Asset:      " << resolved->asset_name << "\n"
                  << "Size:       " << resolved->size.value_or(0) << " bytes\n"
                  << "Verify:     " << resolved->verification << "\n";
      }
      return {};
    }

    if (target.starts_with("https://") || target.starts_with("http://"))
      return std::unexpected("preview is only available for local files or repositories");
    fs::path file = expand_tilde(target, paths.home_dir);
    auto extracted = extract_metadata(file);
    if (!extracted) return std::unexpected(extracted.error());
    auto preview = extracted->to_preview(file);
    if (json) {
      print_json_ok(preview.to_json());
    } else {
      std::cout << "Name:       " << preview.name << "\n"
                << "ID:         " << preview.suggested_id << "\n"
                << "Format:     " << format_to_str(preview.format) << " (" << arch_to_str(preview.arch) << ")\n"
                << "Size:       " << preview.file_size << " bytes\n"
                << "Version:    " << preview.version.value_or("-") << "\n"
                << "WMClass:    " << preview.wm_class.value_or("-") << "\n"
                << "Icon:       " << (preview.has_icon ? "found (sanitized)" : "none") << "\n"
                << "Fallback:   " << (preview.synthetic_fallback ? "true" : "false") << "\n";
      if (preview.upd_info) std::cout << "UpdInfo:    " << *preview.upd_info << "\n";
      if (preview.has_embedded_signature) {
        std::cout << "Signature:  embedded (.sha256_sig"
                  << (preview.has_embedded_sig_key ? " + .sig_key" : "") << ")\n";
      }
      if (preview.suggested_source) {
        std::cout << "Suggested:  " << preview.suggested_source->kind << ":"
                  << preview.suggested_source->repo.value_or(preview.suggested_source->url.value_or(""))
                  << " (" << preview.suggested_source->origin << ")\n";
      }
      for (const auto& w : preview.warnings) std::cout << "Warning:    " << w << "\n";
    }
    return {};
  }

  if (cmd == "run") {
    std::string target;
    bool use_sandbox = false;
    bool no_net = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--sandbox") use_sandbox = true;
      else if (args[i] == "--no-net") no_net = true;
      else if (target.empty()) target = args[i];
      else passthrough.push_back(args[i]);
    }
    if (target.empty()) return std::unexpected("usage: capsule run <FILE> [--sandbox] [--no-net] [-- args...]");
    auto rc = run_appimage_ephemeral(paths, expand_tilde(target, paths.home_dir), use_sandbox, !no_net, passthrough);
    if (!rc) return std::unexpected(rc.error());
    if (*rc != 0) return std::unexpected("AppImage exited with code " + std::to_string(*rc));
    return {};
  }

  bool tighten_db_mode = true;
  if (cmd == "doctor") {
    bool has_fix = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--fix") has_fix = true;
    }
    if (!has_fix) tighten_db_mode = false;
  }
  auto db_res = Database::open(paths.db_path(), tighten_db_mode);
  if (!db_res) return std::unexpected(db_res.error());
  Database& db = *db_res;

  if (cmd == "search") {
    std::string query;
    std::optional<std::string> category;
    size_t limit = 20;
    size_t offset = 0;
    bool refresh = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--refresh") refresh = true;
      else if (args[i] == "--category") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        if (!trim_ascii(*v).empty()) category = trim_ascii(*v);
      } else if (args[i] == "--limit") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        uint64_t n = 0;
        auto res = std::from_chars(v->data(), v->data() + v->size(), n);
        if (res.ec != std::errc{} || res.ptr != v->data() + v->size() || n == 0) {
          return std::unexpected("invalid --limit value: " + *v);
        }
        limit = static_cast<size_t>(std::min<uint64_t>(n, 100));
      } else if (args[i] == "--offset") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        uint64_t n = 0;
        auto res = std::from_chars(v->data(), v->data() + v->size(), n);
        if (res.ec != std::errc{} || res.ptr != v->data() + v->size()) {
          return std::unexpected("invalid --offset value: " + *v);
        }
        offset = static_cast<size_t>(std::min<uint64_t>(n, 10000));
      } else {
        if (!query.empty()) query += ' ';
        query += args[i];
      }
    }
    auto entries = search_catalog(
        paths, query, limit, refresh, &db,
        category ? std::optional<std::string_view>(*category) : std::nullopt,
        offset);
    if (!entries) return std::unexpected(entries.error());
    if (json) {
      Json arr = Json::array();
      for (const auto& e : *entries) arr.push_back(e.to_json());
      print_json_ok(arr);
    } else if (entries->empty()) {
      std::cout << "No matching AppImages found in AppImageHub.\n";
    } else {
      for (const auto& e : *entries) {
        std::printf("%-26s %-34s %s\n",
                    e.name.c_str(),
                    (e.kind + ":" + e.repo).c_str(),
                    e.description.c_str());
      }
    }
    return {};
  }

  if (cmd == "list") {
    bool all = false, summary = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--all") all = true;
      else if (args[i] == "--summary") summary = true;
    }
    auto apps = db.list_apps(all);
    if (!apps) return std::unexpected(apps.error());
    auto all_sources = db.get_all_update_sources();
    if (!all_sources) return std::unexpected(all_sources.error());
    auto all_profiles = db.get_all_launch_profiles();
    if (!all_profiles) return std::unexpected(all_profiles.error());
    auto running_map = find_running_for_apps(*apps);

    Json payload = Json::object();
    if (json && summary) {
      auto storage = compute_storage_stats(paths, *apps);
      payload["apps_total_bytes"] = storage.apps_total_bytes;
      payload["backups_count"] = static_cast<uint64_t>(storage.backups_count);
      payload["backups_total_bytes"] = storage.backups_total_bytes;
      payload["last_checked_at"] = Json::from_optional(db.latest_checked_at());
    }
    Json arr = Json::array();
    std::vector<AppView> views;
    for (auto& app : *apps) {
      auto it = running_map.find(app.id);
      std::vector<uint32_t> pids = (it == running_map.end()) ? std::vector<uint32_t>{} : it->second;
      std::optional<UpdateSource> src;
      if (auto sit = all_sources->find(app.id); sit != all_sources->end()) src = sit->second;
      LaunchProfile prof{.app_id = app.id};
      if (auto pit = all_profiles->find(app.id); pit != all_profiles->end()) prof = pit->second;
      AppView v = db.build_app_view(std::move(app), std::move(pids), std::move(src), std::move(prof));
      if (json) arr.push_back(v.to_json());
      else views.push_back(std::move(v));
    }

    if (json) {
      if (summary) {
        payload["items"] = std::move(arr);
        print_json_ok(payload);
      } else print_json_ok(arr);
    } else if (views.empty()) {
      std::cout << "No AppImages integrated yet. Run `capsule sync` or `capsule integrate <file>`.\n";
    } else {
      for (const auto& v : views) {
        std::string run_tag = v.running ? " [RUNNING]" : "";
        std::string upd_tag;
        if (v.update_available) {
          std::string av = (v.update_source && v.update_source->available_version)
                               ? *v.update_source->available_version
                               : "?";
          upd_tag = std::string(v.version_differs ? " [DIFFERENT VERSION -> " : " [UPDATE -> ") + av + "]";
        }
        std::printf("%-24s %-16s %-18s %s%s%s\n",
                    v.app.id.c_str(),
                    v.app.version.value_or("-").c_str(),
                    v.app.format.c_str(),
                    v.app.name.c_str(),
                    run_tag.c_str(),
                    upd_tag.c_str());
      }
    }
    return {};
  }

  if (cmd == "status") {
    auto settings = db.get_settings(paths);
    if (!settings) return std::unexpected(settings.error());
    auto counts = db.library_counts();
    if (!counts) return std::unexpected(counts.error());
    Json payload = Json::object();
    payload["cli_version"] = CAPSULE_VERSION;
    payload["total"] = counts->total;
    payload["hidden"] = counts->hidden;
    payload["updates_available"] = counts->updates;
    if (json && std::find(args.begin(), args.end(), "--brief") != args.end()) {
      Json sj = settings->to_json();
      auto stored_tok = load_stored_tokens(paths);
      sj["has_github_token"] = stored_tok.github.has_value();
      sj["has_gitlab_token"] = stored_tok.gitlab.has_value();
      payload["settings"] = std::move(sj);
      payload["last_checked_at"] = Json::from_optional(db.latest_checked_at());
      auto dst = systemd_daemon_status(paths, db);
      payload["daemon_check_installed"] = dst.check_timer_installed;
      payload["daemon_watch_installed"] = dst.watch_service_installed;
      print_json_ok(payload);
      return {};
    }
    auto apps = db.list_apps(true);
    if (!apps) return std::unexpected(apps.error());
    auto running_map = find_running_for_apps(*apps);
    StorageStats storage = compute_storage_stats(paths, *apps);
    payload["running"] = static_cast<uint64_t>(running_map.size());
    payload["apps_total_bytes"] = storage.apps_total_bytes;
    payload["backups_count"] = static_cast<uint64_t>(storage.backups_count);
    payload["backups_total_bytes"] = storage.backups_total_bytes;
    payload["last_checked_at"] = Json::from_optional(db.latest_checked_at());
    payload["fuse2_available"] = has_fuse2();
    payload["bwrap_available"] = which_in_path("bwrap").has_value();
    payload["dwarfsextract_available"] = which_in_path("dwarfsextract").has_value();
    payload["appimages_dir"] = settings->resolved_appimages_dir(paths).string();
    payload["db_path"] = paths.db_path().string();

    if (json) {
      print_json_ok(payload);
    } else {
      std::cout << "Capsule " << CAPSULE_VERSION
                << " | Apps: " << apps->size()
                << " | Running: " << running_map.size()
                << " | Updates: " << counts->updates
                << " | Backups: " << storage.backups_count
                << " (" << (storage.backups_total_bytes / (1024 * 1024)) << " MiB)"
                << " | FUSE2: " << (has_fuse2() ? "yes" : "no")
                << " | bwrap: " << (which_in_path("bwrap") ? "yes" : "no") << "\n";
    }
    return {};
  }

  if (cmd == "integrate") {
    std::string source;
    IntegrateOptions opts;
    std::optional<std::string> update_src_spec, glob, tag_prefix;
    bool prereleases = false, allow_unverified = false;

    for (size_t i = 1; i < args.size(); ++i) {
      const auto& a = args[i];
      if (a == "--id") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); opts.id_override = *v; }
      else if (a == "--name") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); opts.name_override = *v; }
      else if (a == "--version") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); opts.version_override = *v; }
      else if (a == "--in-place") opts.in_place = true;
      else if (a == "--copy") opts.copy_instead_of_move = true;
      else if (a == "--side-by-side") opts.side_by_side = true;
      else if (a == "--no-symlink") opts.create_symlink = false;
      else if (a == "--update-source") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); update_src_spec = *v; }
      else if (a == "--glob") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); glob = *v; }
      else if (a == "--tag-prefix") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); tag_prefix = *v; }
      else if (a == "--prereleases") prereleases = true;
      else if (a == "--allow-unverified") allow_unverified = true;
      else if (source.empty()) source = a;
      else return std::unexpected("unexpected argument: " + a);
    }
    if (source.empty()) return std::unexpected("usage: capsule integrate <FILE|HTTPS_URL|REPO>");

    // Check if source is a GitHub/GitLab/Codeberg repository URL or owner/repo shorthand
    if (auto repo_spec = parse_repo_input(source); repo_spec) {
      NetCancelSignalGuard sig_guard;
      auto rec = install_from_repo(
          paths, db, *repo_spec,
          glob ? std::optional<std::string_view>(*glob) : std::nullopt,
          tag_prefix ? std::optional<std::string_view>(*tag_prefix) : std::nullopt,
          prereleases, allow_unverified, opts,
          [&](const UpdateProgressEvent& ev) {
            if (json) std::cout << ev.to_json().dump() << std::endl;
            else if (ev.event == "stage" && ev.message) std::cerr << "[" << ev.app_id << "] " << *ev.message << "\n";
          });
      if (!rec) return std::unexpected(rec.error());
      auto view = db.build_app_view(*rec, {});
      if (!view) return std::unexpected(view.error());
      if (json) print_json_ok(view->to_json());
      else std::cout << "Integrated " << view->app.name << " (" << view->app.id << ") from "
                     << repo_spec->kind << ":" << repo_spec->repo << "\n";
      return {};
    }

    if (update_src_spec) {
      auto src = parse_source_spec("", *update_src_spec);
      if (!src) return std::unexpected(src.error());
      src->filename_glob = glob;
      src->tag_prefix = tag_prefix;
      src->allow_prereleases = prereleases;
      src->allow_unverified = allow_unverified;
      opts.source = *src;
    }
    fs::path local_path;
    std::optional<std::string> downloaded_url;
    std::optional<std::string> downloaded_etag;
    if (source.starts_with("https://") || source.starts_with("http://")) {
      if (!allow_unverified)
        return std::unexpected("direct links lack a trusted digest (use --allow-unverified for a trusted download)");
      if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
      auto settings = db.get_settings(paths);
      if (!settings) return std::unexpected(settings.error());
      fs::path target_dir = settings->resolved_appimages_dir(paths);
      std::error_code ec;
      fs::create_directories(target_dir, ec);

      HttpClient client;
      auto valid = client.validate_url(source);
      if (!valid) return std::unexpected(valid.error());
      if (auto sp = check_free_disk_space(target_dir, 256ULL * 1024ULL * 1024ULL); !sp) {
        return std::unexpected(sp.error());
      }
      std::string fname = filename_from_url(*valid);

      std::string tmpl = (target_dir / ".capsule-dl-XXXXXX").string();
      int fd = ::mkstemp(tmpl.data());
      if (fd < 0) return std::unexpected("failed to create temp file");
      ::close(fd);
      fs::path tmp_path(tmpl);
      NetCancelSignalGuard sig_guard;
      auto dl = client.download_to_file(*valid, tmp_path, kMaxDownloadBytes, nullptr, kHashSha256);
      if (!dl) {
        fs::remove(tmp_path, ec);
        return std::unexpected(dl.error());
      }
      downloaded_url = *valid;
      downloaded_etag = dl->etag;
      opts.download_name = fname;
      local_path = tmp_path;
    } else {
      local_path = expand_tilde(source, paths.home_dir);
    }

    auto rec = integrate_appimage(paths, db, local_path, opts);
    if (opts.download_name) {
      std::error_code ec;
      fs::remove(local_path, ec);
    }
    if (!rec) return std::unexpected(rec.error());

    if (!opts.source && downloaded_url) {
      auto cur_src = db.get_update_source(rec->id);
      if (cur_src && !cur_src->has_value()) {
        if (auto inferred = infer_source_from_download_url(*downloaded_url, allow_unverified); inferred) {
          inferred->app_id = rec->id;
          if (inferred->kind == "static" && downloaded_etag) {
            inferred->etag = downloaded_etag;
            std::string ver = trim_ascii(*downloaded_etag);
            while (!ver.empty() && ver.front() == '"') ver.erase(ver.begin());
            while (!ver.empty() && ver.back() == '"') ver.pop_back();
            if (!rec->version && !ver.empty()) {
              rec->version = ver;
              (void)db.upsert_app(*rec);
            }
          }
          (void)db.upsert_update_source(*inferred);
        }
      }
    }

    auto view = db.build_app_view(*rec, {});
    if (!view) return std::unexpected(view.error());
    if (json) print_json_ok(view->to_json());
    else std::cout << "Integrated " << view->app.name << " (" << view->app.id << ") -> " << view->app.file_path << "\n";
    return {};
  }

  if (cmd == "launch") {
    std::string target;
    bool new_instance = false;
    uint32_t delay_secs = 0;
    std::optional<std::string> action_id;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--new-instance") new_instance = true;
      else if (args[i] == "--action") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        action_id = *v;
      } else if (args[i] == "--delay") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        uint64_t n = 0;
        auto res = std::from_chars(v->data(), v->data() + v->size(), n);
        if (res.ec != std::errc{} || res.ptr != v->data() + v->size()) {
          return std::unexpected("invalid --delay value: " + *v);
        }
        delay_secs = static_cast<uint32_t>(std::min<uint64_t>(n, 300));
      } else if (target.empty()) target = args[i];
      else passthrough.push_back(args[i]);
    }
    if (target.empty()) return std::unexpected("usage: capsule launch <TARGET> [--new-instance] [--action <ID>] [--delay <SECS>] [-- args...]");
    auto focused = launch_app(
        paths, db, target, new_instance, passthrough,
        action_id ? std::optional<std::string_view>(*action_id) : std::nullopt,
        delay_secs);
    if (!focused) return std::unexpected(focused.error());
    if (*focused && json) {
      Json o = Json::object();
      o["focused_existing"] = true;
      print_json_ok(o);
    }
    return {};
  }

  if (cmd == "quit") {
    if (args.size() < 2) return std::unexpected("usage: capsule quit <TARGET>");
    auto app = db.find_app_by_target(args[1]);
    if (!app) return std::unexpected(app.error());
    if (!*app) return std::unexpected("AppImage '" + args[1] + "' not found");
    bool stopped = quit_app((*app)->file_path, std::chrono::seconds(5));
    if (json) {
      Json o = Json::object();
      o["app_id"] = (*app)->id;
      o["stopped"] = stopped;
      print_json_ok(o);
    } else {
      std::cout << (stopped ? "Stopped " : "Not running: ") << (*app)->name << "\n";
    }
    return {};
  }

  if (cmd == "check") {
    std::optional<std::string> target;
    bool notify = false;
    bool auto_update = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--notify") notify = true;
      else if (args[i] == "--auto-update") auto_update = true;
      else if (!target) target = args[i];
    }
    auto res = check_updates(paths, db, target ? std::optional<std::string_view>(*target) : std::nullopt, notify, auto_update);
    if (!res) return std::unexpected(res.error());
    if (json) {
      Json arr = Json::array();
      for (const auto& r : *res) arr.push_back(r.to_json());
      print_json_ok(arr);
    } else if (res->empty()) {
      std::cout << "No apps with configured update sources.\n";
    } else {
      for (const auto& r : *res) {
        std::string badge = r.status;
        if (r.status == "auto_updated") {
          badge = "AUTO-UPDATED -> " + r.current_version.value_or(r.available_version.value_or("latest")) +
                  " [" + r.verification.value_or("verified") + "]";
        } else if (r.status == "update_available") {
          badge = std::string(r.version_differs ? "DIFFERENT VERSION " : "UPDATE ") + r.current_version.value_or("?") + " -> " +
                  r.available_version.value_or("?") + " [" + r.verification.value_or("none") + "]";
        } else if (r.status == "not_modified") {
          badge = "up to date (304 cached)";
        } else if (r.status == "up_to_date") {
          badge = "up to date";
        } else if (r.status == "pinned") {
          badge = "pinned (skipped)";
        } else if (r.status == "error") {
          badge = "ERROR: " + r.error.value_or("unknown");
        }
        std::printf("%-24s %s\n", r.app_id.c_str(), badge.c_str());
      }
    }
    return {};
  }

  if (cmd == "versions") {
    std::string target;
    size_t limit = 15;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--limit") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        uint64_t n = 0;
        auto res = std::from_chars(v->data(), v->data() + v->size(), n);
        if (res.ec != std::errc{} || res.ptr != v->data() + v->size() || n == 0) {
          return std::unexpected("invalid --limit value: " + *v);
        }
        limit = static_cast<size_t>(std::min<uint64_t>(n, 50));
      } else if (target.empty()) {
        target = args[i];
      } else {
        return std::unexpected("unexpected argument for versions: " + args[i]);
      }
    }
    if (target.empty()) return std::unexpected("usage: capsule versions <TARGET> [--limit N]");
    auto rels = list_releases(paths, db, target, limit);
    if (!rels) return std::unexpected(rels.error());
    if (json) {
      Json arr = Json::array();
      for (const auto& r : *rels) arr.push_back(r.to_json());
      print_json_ok(arr);
    } else if (rels->empty()) {
      std::cout << "No matching AppImage releases found.\n";
    } else {
      for (const auto& r : *rels) {
        std::printf("%-18s %-11s %-10s %s%s\n",
                    r.tag.c_str(),
                    r.published_at ? r.published_at->substr(0, std::min<size_t>(10, r.published_at->size())).c_str() : "-",
                    r.verification.c_str(),
                    r.asset_name.c_str(),
                    r.prerelease ? " [prerelease]" : "");
      }
    }
    return {};
  }

  if (cmd == "update") {
    std::optional<std::string> target;
    std::optional<std::string> version_override;
    bool all = false, allow_unverified = false, verified_only = false, skip_running = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--all") all = true;
      else if (args[i] == "--allow-unverified") allow_unverified = true;
      else if (args[i] == "--verified-only") verified_only = true;
      else if (args[i] == "--skip-running") skip_running = true;
      else if (args[i] == "--version") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        version_override = *v;
      } else if (!target) target = args[i];
    }
    if (all && version_override) return std::unexpected("--version cannot be combined with --all");
    if (verified_only && allow_unverified) return std::unexpected("--verified-only cannot be combined with --allow-unverified");

    std::vector<std::string> targets;
    if (all) {
      auto apps = db.list_apps(false);
      if (!apps) return std::unexpected(apps.error());
      for (auto& a : *apps) {
        auto v = db.build_app_view(a, {});
        if (v && v->update_available && !v->version_differs &&
            !(v->update_source && v->update_source->pinned)) {
          targets.push_back(v->app.id);
        }
      }
    } else if (target) {
      targets.push_back(*target);
    } else {
      return std::unexpected("specify an app target or pass --all");
    }

    Json updated_arr = Json::array();
    Json skipped_arr = Json::array();
    Json failures_arr = Json::array();
    std::string first_err;
    size_t ok_count = 0;

    NetCancelSignalGuard sig_guard;
    for (const auto& t : targets) {
      auto res = apply_update(
          paths, db, t, allow_unverified,
          [&](const UpdateProgressEvent& ev) {
            if (json) {
              std::cout << ev.to_json().dump() << std::endl;
            } else if (ev.event == "stage" && ev.message) {
              std::cerr << "[" << ev.app_id << "] " << *ev.message << "\n";
            }
          },
          version_override ? std::optional<std::string_view>(*version_override) : std::nullopt,
          verified_only,
          skip_running);
      if (res) {
        ++ok_count;
        updated_arr.push_back(res->to_json());
        if (!json) {
          std::cout << "Updated " << res->name << " -> " << res->new_version.value_or("latest")
                    << " [" << res->verification << "]";
          if (!res->backup_saved) std::cout << " (no new rollback backup)";
          if (res->used_delta) {
            std::cout << " (zsync delta: reused " << (res->reused_bytes / 1024)
                      << " KiB, downloaded " << (res->downloaded_bytes / 1024) << " KiB)";
          }
          std::cout << "\n";
        }
      } else if ((verified_only || skip_running) && res.error().starts_with("skipped: ")) {
        Json pair = Json::array();
        pair.push_back(t);
        pair.push_back(res.error().substr(9));
        skipped_arr.push_back(std::move(pair));
        if (!json) {
          std::cout << "Skipped " << t << ": " << res.error().substr(9) << "\n";
        }
      } else {
        if (first_err.empty()) first_err = res.error();
        Json pair = Json::array();
        pair.push_back(t);
        pair.push_back(res.error());
        failures_arr.push_back(std::move(pair));
        if (json) {
          Json err_ev = Json::object();
          err_ev["event"] = "error";
          err_ev["app_id"] = t;
          err_ev["message"] = res.error();
          std::cout << err_ev.dump() << std::endl;
        } else {
          std::cerr << "Update failed for " << t << ": " << res.error() << "\n";
        }
      }
    }

    if (!first_err.empty() && ok_count == 0 && skipped_arr.as_array().empty()) {
      return std::unexpected("update failed: " + first_err);
    }
    if (json) {
      Json out = Json::object();
      out["updated"] = std::move(updated_arr);
      out["skipped"] = std::move(skipped_arr);
      out["failures"] = std::move(failures_arr);
      print_json_ok(out);
    }
    return {};
  }

  if (cmd == "rollback") {
    if (args.size() < 2) return std::unexpected("usage: capsule rollback <TARGET>");
    auto rec = rollback_app(paths, db, args[1]);
    if (!rec) return std::unexpected(rec.error());
    if (json) print_json_ok(rec->to_json());
    else std::cout << "Rolled back " << rec->name << " to " << rec->version.value_or("previous") << "\n";
    return {};
  }

  if (cmd == "remove") {
    std::string target;
    bool trash = false, del = false, clean_data = false;
    std::vector<std::string> dirs;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--trash") trash = true;
      else if (args[i] == "--delete-file") del = true;
      else if (args[i] == "--clean-data") clean_data = true;
      else if (args[i] == "--data-dir") {
        auto dir = need_val(args, i, args[i]);
        if (!dir) return std::unexpected(dir.error());
        dirs.push_back(*dir);
      }
      else if (target.empty()) target = args[i];
    }
    if (target.empty()) return std::unexpected("usage: capsule remove <TARGET> [--trash|--delete-file] [--data-dir PATH ... | --clean-data]");
    if (clean_data && !dirs.empty()) return std::unexpected("choose either --data-dir or --clean-data");
    if (trash && del) return std::unexpected("--trash and --delete-file are mutually exclusive");
    auto rec = remove_app(paths, db, target, del, trash, clean_data, dirs);
    if (!rec) return std::unexpected(rec.error());
    if (json) {
      Json o = Json::object();
      o["removed"] = rec->id;
      o["name"] = rec->name;
      o["trashed"] = trash;
      o["deleted_file"] = del;
      o["cleaned_data"] = clean_data || !dirs.empty();
      print_json_ok(o);
    } else {
      std::cout << "Removed " << rec->name << " (" << rec->id << ")"
                << ((clean_data || !dirs.empty()) ? " and cleaned app data" : "") << "\n";
    }
    return {};
  }

  if (cmd == "inspect-data") {
    if (args.size() < 2) return std::unexpected("usage: capsule inspect-data <TARGET>");
    auto app = db.find_app_by_target(args[1]);
    if (!app) return std::unexpected(app.error());
    if (!*app) return std::unexpected("AppImage '" + args[1] + "' not found");
    auto dirs = discover_app_data_dirs(paths, **app);
    uint64_t total = 0;
    Json arr = Json::array();
    for (const auto& d : dirs) {
      total += d.size_bytes;
      Json item = Json::object();
      item["path"] = d.path;
      item["kind"] = d.kind;
      item["size_bytes"] = d.size_bytes;
      arr.push_back(std::move(item));
    }
    if (json) {
      Json o = Json::object();
      o["app_id"] = (*app)->id;
      o["dirs"] = std::move(arr);
      o["total_bytes"] = total;
      print_json_ok(o);
    } else if (dirs.empty()) {
      std::cout << "No app data or sandbox directories detected for " << (*app)->name << ".\n";
    } else {
      for (const auto& d : dirs) {
        std::cout << "[" << d.kind << "] " << d.path << " (" << (d.size_bytes / 1024) << " KiB)\n";
      }
    }
    return {};
  }

  if (cmd == "extract") {
    std::string target;
    std::optional<fs::path> output_dir;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--output" || args[i] == "-o") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        output_dir = expand_tilde(*v, paths.home_dir);
      } else if (target.empty()) {
        target = args[i];
      }
    }
    if (target.empty()) return std::unexpected("usage: capsule extract <TARGET|FILE> [--output <DIR>]");
    auto rep = extract_appimage_to_dir(paths, db, target, output_dir);
    if (!rep) return std::unexpected(rep.error());
    if (json) {
      print_json_ok(rep->to_json());
    } else {
      std::cout << "Extracted " << rep->target << " (" << rep->format << ") -> " << rep->output_dir << "\n";
    }
    return {};
  }

  if (cmd == "doctor") {
    bool fix = false;
    bool refresh_icons = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--fix") fix = true;
      else if (args[i] == "--refresh-icons") refresh_icons = true;
      else return std::unexpected("unknown option for doctor: " + args[i]);
    }
    auto rep = run_doctor(paths, db, fix, refresh_icons);
    if (!rep) return std::unexpected(rep.error());
    if (json) {
      print_json_ok(rep->to_json());
    } else if (rep->issues.empty()) {
      std::cout << "Library healthy: no issues found.\n";
    } else {
      for (const auto& iss : rep->issues) {
        std::cout << (iss.fixed ? "[FIXED] " : "[ISSUE] ") << iss.app_id << " (" << iss.kind
                  << "): " << iss.message << "\n";
      }
      std::cout << "Summary: " << rep->issues.size() << " issue(s), " << rep->fixed_count
                << " fixed, " << rep->unfixable_count << " remaining.\n";
    }
    return {};
  }

  if (cmd == "verify") {
    std::optional<std::string> target;
    bool all = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--all") all = true;
      else if (!target) target = args[i];
      else return std::unexpected("unexpected argument for verify: " + args[i]);
    }
    if (all && target) return std::unexpected("--all cannot be combined with a target");
    auto res = verify_installed_apps(db, target ? std::optional<std::string_view>(*target) : std::nullopt);
    if (!res) return std::unexpected(res.error());
    size_t failures = 0;
    Json arr = Json::array();
    for (const auto& r : *res) {
      if (r.status == "mismatch" || r.status == "missing" || r.status == "error" ||
          r.gpg_status == "embedded_invalid") {
        ++failures;
      }
      arr.push_back(r.to_json());
    }
    if (json) {
      Json out = Json::object();
      out["items"] = std::move(arr);
      out["failures"] = static_cast<uint64_t>(failures);
      print_json_ok(out);
    } else if (res->empty()) {
      std::cout << "No integrated AppImages to verify.\n";
    } else {
      for (const auto& r : *res) {
        std::string extra;
        if (r.has_embedded_signature) extra += " [embedded-sig]";
        if (r.gpg_status != "none") extra += " [gpg:" + r.gpg_status + "]";
        std::printf("%-24s %-12s%s\n", r.app_id.c_str(), r.status.c_str(), extra.c_str());
      }
      if (failures > 0) {
        return std::unexpected(std::to_string(failures) + " AppImage(s) failed integrity verification");
      }
    }
    return {};
  }

  if (cmd == "history") {
    std::optional<std::string> target;
    size_t limit = 30;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--limit") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        uint64_t n = 0;
        auto parsed = std::from_chars(v->data(), v->data() + v->size(), n);
        if (parsed.ec != std::errc{} || parsed.ptr != v->data() + v->size() || n == 0) {
          return std::unexpected("invalid --limit value: " + *v);
        }
        limit = static_cast<size_t>(std::min<uint64_t>(n, 200));
      } else if (!target) {
        target = args[i];
      } else {
        return std::unexpected("unexpected argument for history: " + args[i]);
      }
    }
    std::optional<std::string> app_id;
    if (target) {
      auto found = db.find_app_by_target(*target);
      if (!found) return std::unexpected(found.error());
      app_id = *found ? (*found)->id : *target;
    }
    auto entries = db.list_update_history(app_id ? std::optional<std::string_view>(*app_id) : std::nullopt, limit);
    if (!entries) return std::unexpected(entries.error());
    if (json) {
      Json arr = Json::array();
      for (const auto& e : *entries) arr.push_back(e.to_json());
      print_json_ok(arr);
    } else if (entries->empty()) {
      std::cout << "No update history recorded yet.\n";
    } else {
      for (const auto& e : *entries) {
        std::string delta_info = e.used_delta
                                     ? (" delta saved " + std::to_string(e.bytes_saved / 1024) + " KiB")
                                     : "";
        std::printf("%-20s %-20s %s -> %s [%s]%s\n",
                    e.created_at.c_str(),
                    e.app_id.c_str(),
                    e.from_version.value_or("?").c_str(),
                    e.to_version.value_or("?").c_str(),
                    e.verification.c_str(),
                    delta_info.c_str());
      }
    }
    return {};
  }

  if (cmd == "source") {
    if (args.size() < 2) return std::unexpected("usage: capsule source <TARGET> [options]");
    std::string target = args[1];
    auto app = db.find_app_by_target(target);
    if (!app) return std::unexpected(app.error());
    if (!*app) return std::unexpected("AppImage '" + target + "' not found");

    bool clear = false, detect = false, mutated = false;
    std::optional<std::string> kind, repo, url, glob, tag_prefix;
    std::optional<bool> prereleases, allow_unverified, pinned;

    for (size_t i = 2; i < args.size(); ++i) {
      const auto& a = args[i];
      if (a == "--clear") clear = true;
      else if (a == "--detect") detect = true;
      else if (a == "--kind") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); kind = *v; mutated = true; }
      else if (a == "--repo") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); repo = *v; mutated = true; }
      else if (a == "--url") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); url = *v; mutated = true; }
      else if (a == "--glob") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); glob = *v; mutated = true; }
      else if (a == "--tag-prefix") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); tag_prefix = *v; mutated = true; }
      else if (a == "--prereleases") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        auto b = parse_bool_flag(*v); if (!b) return std::unexpected(b.error());
        prereleases = *b; mutated = true;
      } else if (a == "--allow-unverified") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        auto b = parse_bool_flag(*v); if (!b) return std::unexpected(b.error());
        allow_unverified = *b; mutated = true;
      } else if (a == "--pin") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        auto b = parse_bool_flag(*v); if (!b) return std::unexpected(b.error());
        pinned = *b; mutated = true;
      } else {
        return std::unexpected("unknown option for source: " + a);
      }
    }

    if (clear && (detect || mutated)) return std::unexpected("--clear cannot be combined with other options");
    if (detect && mutated) return std::unexpected("--detect cannot be combined with manual source options");

    auto lock = AppLock::acquire(paths, (*app)->id);
    if (!lock) return std::unexpected(lock.error());
    if (clear) {
      if (auto ok = db.delete_update_source((*app)->id); !ok) return std::unexpected(ok.error());
      if (json) {
        Json o = Json::object();
        o["app_id"] = (*app)->id;
        o["cleared"] = true;
        print_json_ok(o);
      } else {
        std::cout << "Cleared update source for " << (*app)->name << "\n";
      }
      return {};
    }

    if (detect) {
      auto extracted = extract_metadata(fs::path((*app)->file_path));
      if (!extracted) return std::unexpected(extracted.error());
      std::optional<SuggestedSource> detected = extracted->suggested_source;
      if (!detected && extracted->generic_electron_yml_url) {
        if (auto probed = probe_electron_yml_url(*extracted->generic_electron_yml_url,
                                                 parse_arch_str((*app)->arch));
            probed) {
          detected = SuggestedSource{
              .kind = "electron-yml",
              .url = *extracted->generic_electron_yml_url,
              .origin = "electron_yml_probe",
          };
        }
      }
      if (!detected) {
        return std::unexpected("no embedded update source detected for '" + (*app)->name + "'");
      }
      const auto& ss = *detected;
      auto cur = db.get_update_source((*app)->id);
      if (!cur) return std::unexpected(cur.error());
      UpdateSource src;
      src.app_id = (*app)->id;
      src.kind = ss.kind;
      src.repo = ss.repo;
      src.url = ss.url;
      src.filename_glob = ss.filename_glob;
      src.tag_prefix = ss.tag_prefix;
      src.allow_prereleases = ss.allow_prereleases;
      if (*cur && src.same_origin(**cur)) {
        src = **cur;
      }
      if (auto ok = db.upsert_update_source(src); !ok) return std::unexpected(ok.error());
      if (json) {
        Json out = src.to_json();
        out["origin"] = ss.origin;
        print_json_ok(out);
      } else {
        std::cout << "Detected update source for " << (*app)->name << ": " << src.kind << ":"
                  << src.repo.value_or(src.url.value_or("")) << " (" << ss.origin << ")\n";
      }
      return {};
    }

    if (mutated) {
      auto cur = db.get_update_source((*app)->id);
      if (!cur) return std::unexpected(cur.error());
      UpdateSource src = cur->value_or(UpdateSource{.app_id = (*app)->id, .kind = "github"});
      if (kind) src.kind = to_lower_ascii(*kind);
      if (src.kind != "github" && src.kind != "gitlab" && src.kind != "codeberg" &&
          src.kind != "forgejo" && src.kind != "zsync" && src.kind != "static" &&
          src.kind != "electron-yml") {
        return std::unexpected("unsupported update source kind '" + src.kind + "'");
      }
      if (repo) src.repo = repo->empty() ? std::nullopt : repo;
      if (url) src.url = url->empty() ? std::nullopt : url;
      if (src.repo && !is_valid_repo_slug(*src.repo, src.kind == "gitlab")) {
        return std::unexpected("invalid repository format (expected owner/repo): " + *src.repo);
      }
      if (src.url && !src.url->starts_with("https://")) {
        return std::unexpected("source URL must use https://");
      }
      if (glob) src.filename_glob = glob->empty() ? std::nullopt : glob;
      if (tag_prefix) src.tag_prefix = tag_prefix->empty() ? std::nullopt : tag_prefix;
      if (prereleases) src.allow_prereleases = *prereleases;
      if (allow_unverified) src.allow_unverified = *allow_unverified;
      if (pinned) src.pinned = *pinned;
      if (*cur && !src.same_origin(**cur)) {
        src.reset_cache();
        if (!allow_unverified) src.allow_unverified = false;
      }
      if (auto ok = db.upsert_update_source(src); !ok) return std::unexpected(ok.error());
      if (json) print_json_ok(src.to_json());
      else std::cout << "Saved update source for " << (*app)->name << " (" << src.kind << ")\n";
    } else {
      auto cur = db.get_update_source((*app)->id);
      if (!cur) return std::unexpected(cur.error());
      if (json) print_json_ok(*cur ? (*cur)->to_json() : Json(nullptr));
      else if (*cur) std::cout << (*cur)->to_json().dump() << "\n";
      else std::cout << "No update source configured for " << (*app)->name << "\n";
    }
    return {};
  }

  if (cmd == "config") {
    if (args.size() < 2) return std::unexpected("usage: capsule config <TARGET> [options]");
    std::string target = args[1];
    auto app = db.find_app_by_target(target);
    if (!app) return std::unexpected(app.error());
    if (!*app) return std::unexpected("AppImage '" + target + "' not found");

    auto lock = AppLock::acquire(paths, (*app)->id);
    if (!lock) return std::unexpected(lock.error());
    auto prof_res = db.get_launch_profile((*app)->id);
    if (!prof_res) return std::unexpected(prof_res.error());
    LaunchProfile prof = *prof_res;
    bool mutated = false;
    bool symlink_changed = false, autostart_changed = false, wm_class_changed = false;
    std::optional<bool> favorite_change;

    for (size_t i = 2; i < args.size(); ++i) {
      const auto& a = args[i];
      if (a == "--args") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); prof.args = *v; mutated = true; }
      else if (a == "--env-clear") { prof.env.clear(); mutated = true; }
      else if (a == "--env") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        size_t eq = v->find('=');
        if (eq == std::string::npos || eq == 0) return std::unexpected("invalid --env (expected KEY=VALUE)");
        std::string key = v->substr(0, eq);
        if (!is_valid_env_key(key)) return std::unexpected("invalid environment variable name: " + key);
        prof.env[std::move(key)] = v->substr(eq + 1);
        mutated = true;
      } else if (a == "--unset-env") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        prof.env.erase(*v);
        mutated = true;
      } else if (a == "--hidpi") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); prof.hidpi_scale = *v; mutated = true; }
      else if (a == "--wayland") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); prof.wayland_hint = *v; mutated = true; }
      else if (a == "--wrapper") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); prof.custom_wrapper = *v; mutated = true; }
      else if (a == "--sandbox-paths") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); prof.sandbox_extra_paths = *v; mutated = true; }
      else if (a == "--wm-class") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); prof.custom_wm_class = sanitize_desktop_value(trim_ascii(*v)); mutated = true; wm_class_changed = true; }
      else if (a == "--autostart-delay") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        uint64_t n = 0;
        auto res = std::from_chars(v->data(), v->data() + v->size(), n);
        if (res.ec != std::errc{} || res.ptr != v->data() + v->size()) {
          return std::unexpected("invalid --autostart-delay value: " + *v);
        }
        prof.autostart_delay = static_cast<uint32_t>(std::min<uint64_t>(n, 300));
        mutated = true;
        autostart_changed = true;
      } else if (a == "--gamemode" || a == "--mangohud" || a == "--sandbox" ||
                 a == "--sandbox-net" || a == "--sandbox-strict-dev" || a == "--portable-home" ||
                 a == "--extract-and-run" || a == "--symlink" || a == "--autostart" || a == "--favorite") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        auto b = parse_bool_flag(*v); if (!b) return std::unexpected(b.error());
        if (a == "--gamemode") { prof.gamemode = *b; mutated = true; }
        else if (a == "--mangohud") { prof.mangohud = *b; mutated = true; }
        else if (a == "--sandbox") { prof.sandbox = *b; mutated = true; }
        else if (a == "--sandbox-net") { prof.sandbox_net = *b; mutated = true; }
        else if (a == "--sandbox-strict-dev") { prof.sandbox_strict_dev = *b; mutated = true; }
        else if (a == "--portable-home") { prof.portable_home = *b; mutated = true; }
        else if (a == "--extract-and-run") { prof.extract_and_run = *b; mutated = true; }
        else if (a == "--symlink") { prof.manage_symlink = *b; mutated = true; symlink_changed = true; }
        else if (a == "--autostart") { prof.autostart = *b; mutated = true; autostart_changed = true; }
        else if (a == "--favorite") { favorite_change = *b; }
      } else {
        return std::unexpected("unknown option for config: " + a);
      }
    }

    if (prof.sandbox && !trim_ascii(prof.custom_wrapper).empty())
      return std::unexpected("Bubblewrap and a custom wrapper cannot be enabled together");
    if (prof.sandbox && prof.portable_home)
      return std::unexpected("Bubblewrap sandbox and portable home cannot be enabled together");
    if (symlink_changed) {
      if (auto ok = set_cli_symlink(paths, **app, prof.manage_symlink); !ok) return std::unexpected(ok.error());
      if (auto ok = db.upsert_app(**app); !ok) return std::unexpected(ok.error());
    }
    if (favorite_change) {
      if (auto ok = db.set_favorite((*app)->id, *favorite_change); !ok) return std::unexpected(ok.error());
    }
    if (mutated) {
      if (autostart_changed) {
        if (auto ok = set_app_autostart(paths, **app, prof.autostart, prof.autostart_delay); !ok) {
          return std::unexpected(ok.error());
        }
      }
      if (wm_class_changed) {
        std::error_code ec;
        if (fs::is_regular_file((*app)->desktop_path, ec)) {
          std::ifstream din((*app)->desktop_path);
          if (din) {
            std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
            if (auto df = DesktopFile::parse(txt); df) {
              if (!prof.custom_wm_class.empty()) df->set("StartupWMClass", prof.custom_wm_class);
              else if ((*app)->wm_class && !(*app)->wm_class->empty()) df->set("StartupWMClass", *(*app)->wm_class);
              else df->remove_key("StartupWMClass");
              if (auto ok = write_desktop((*app)->desktop_path, *df, (*app)->id); !ok) {
                return std::unexpected(ok.error());
              }
            }
          }
        }
      }
      if (auto ok = db.upsert_launch_profile(prof); !ok) return std::unexpected(ok.error());
    }
    if (json) {
      Json out = prof.to_json();
      if (favorite_change) out["favorite"] = *favorite_change;
      print_json_ok(out);
    } else {
      std::cout << prof.to_json().dump() << "\n";
    }
    return {};
  }

  if (cmd == "set-icon") {
    if (args.size() < 3) return std::unexpected("usage: capsule set-icon <TARGET> <IMAGE_PATH>");
    auto rec = set_app_custom_icon(paths, db, args[1], expand_tilde(args[2], paths.home_dir));
    if (!rec) return std::unexpected(rec.error());
    if (json) print_json_ok(rec->to_json());
    else std::cout << "Updated icon for " << rec->name << " -> " << rec->icon_path.value_or("") << "\n";
    return {};
  }

  if (cmd == "reset-icon") {
    if (args.size() < 2) return std::unexpected("usage: capsule reset-icon <TARGET>");
    auto rec = reset_app_icon(paths, db, args[1]);
    if (!rec) return std::unexpected(rec.error());
    if (json) print_json_ok(rec->to_json());
    else std::cout << "Restored embedded icon for " << rec->name << "\n";
    return {};
  }

  if (cmd == "rename") {
    if (args.size() < 2) return std::unexpected("usage: capsule rename <TARGET> [NEW_NAME | --reset]");
    std::optional<std::string> new_name;
    if (args.size() >= 3 && args[2] != "--reset") {
      std::string joined;
      for (size_t i = 2; i < args.size(); ++i) {
        if (i > 2) joined += ' ';
        joined += args[i];
      }
      new_name = std::move(joined);
    }
    auto rec = rename_app(
        paths, db, args[1],
        new_name ? std::optional<std::string_view>(*new_name) : std::nullopt);
    if (!rec) return std::unexpected(rec.error());
    if (json) print_json_ok(rec->to_json());
    else std::cout << "Renamed " << rec->id << " -> " << rec->name << "\n";
    return {};
  }

  if (cmd == "hide" || cmd == "unhide") {
    if (args.size() < 2) return std::unexpected("usage: capsule " + cmd + " <TARGET>");
    bool hidden = (cmd == "hide");
    auto rec = set_app_hidden(paths, db, args[1], hidden);
    if (!rec) return std::unexpected(rec.error());
    if (json) print_json_ok(rec->to_json());
    else std::cout << (hidden ? "Hidden " : "Shown ") << rec->name << " in desktop launcher\n";
    return {};
  }

  if (cmd == "cleanup-backups") {
    auto rep = cleanup_backups(paths, db);
    if (!rep) return std::unexpected(rep.error());
    if (json) print_json_ok(rep->to_json());
    else std::cout << "Removed " << rep->removed_count << " backup(s), freed "
                   << (rep->freed_bytes / (1024 * 1024)) << " MiB\n";
    return {};
  }

  if (cmd == "export") {
    bool omit_env = false;
    std::optional<fs::path> output_path;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--output" || args[i] == "-o") {
        auto v = need_val(args, i, args[i]);
        if (!v) return std::unexpected(v.error());
        output_path = fs::absolute(expand_tilde(*v, paths.home_dir));
      } else if (args[i] == "--omit-env") omit_env = true;
      else return std::unexpected("unknown export option: " + args[i]);
    }
    auto settings = db.get_settings(paths);
    if (!settings) return std::unexpected(settings.error());
    auto apps = db.list_apps(true);
    if (!apps) return std::unexpected(apps.error());
    auto all_sources = db.get_all_update_sources();
    if (!all_sources) return std::unexpected(all_sources.error());
    auto all_profiles = db.get_all_launch_profiles();
    if (!all_profiles) return std::unexpected(all_profiles.error());

    Json bundle = Json::object();
    bundle["schema_version"] = kSchemaVersion;
    bundle["exported_at"] = now_iso();
    bundle["capsule_version"] = CAPSULE_VERSION;
    bundle["settings"] = settings->to_json();

    Json app_list = Json::array();
    for (const auto& a : *apps) {
      Json item = Json::object();
      item["id"] = a.id;
      item["name"] = a.name;
      item["custom_name"] = Json::from_optional(a.custom_name);
      item["favorite"] = a.favorite;
      item["hidden"] = a.hidden;
      if (auto sit = all_sources->find(a.id); sit != all_sources->end()) {
        const auto& src = sit->second;
        Json sj = Json::object();
        sj["kind"] = src.kind;
        sj["repo"] = Json::from_optional(src.repo);
        sj["url"] = Json::from_optional(src.url);
        sj["filename_glob"] = Json::from_optional(src.filename_glob);
        sj["tag_prefix"] = Json::from_optional(src.tag_prefix);
        sj["allow_prereleases"] = src.allow_prereleases;
        sj["allow_unverified"] = src.allow_unverified;
        sj["pinned"] = src.pinned;
        item["update_source"] = std::move(sj);
      } else {
        item["update_source"] = nullptr;
      }
      LaunchProfile prof;
      if (auto pit = all_profiles->find(a.id); pit != all_profiles->end()) {
        prof = pit->second;
      } else {
        prof.app_id = a.id;
      }
      item["launch_profile"] = prof.to_json();
      if (omit_env) item["launch_profile"].as_object_mut().erase("env");
      app_list.push_back(std::move(item));
    }
    bundle["apps"] = std::move(app_list);

    if (output_path) {
      std::string dumped = bundle.dump() + "\n";
      if (auto ok = atomic_write_bytes(
              *output_path,
              std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(dumped.data()), dumped.size()),
              0600);
          !ok) {
        return std::unexpected(ok.error());
      }
      if (json) {
        Json res = Json::object();
        res["output"] = output_path->string();
        res["count"] = static_cast<uint64_t>(apps->size());
        print_json_ok(res);
      } else {
        std::cout << "Exported " << apps->size() << " app(s) to " << output_path->string() << "\n";
      }
    } else if (json) {
      print_json_ok(bundle);
    } else {
      std::cout << bundle.dump() << "\n";
    }
    return {};
  }

  if (cmd == "import" || cmd == "preview-import") {
    std::string input_path;
    bool do_install = false, dry_run = cmd == "preview-import", include_launch = false, merge = false;
    std::optional<std::string> expected_sha;
    bool allow_unverified = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--install") do_install = true;
      else if (args[i] == "--dry-run") dry_run = true;
      else if (args[i] == "--merge") merge = true;
      else if (args[i] == "--include-launch") include_launch = true;
      else if (args[i] == "--expect-sha256") {
        auto digest = need_val(args, i, args[i]);
        if (!digest) return std::unexpected(digest.error());
        expected_sha = *digest;
      }
      else if (args[i] == "--allow-unverified") allow_unverified = true;
      else if (input_path.empty() && !args[i].starts_with("--")) input_path = args[i];
      else return std::unexpected("unexpected import argument: " + args[i]);
    }
    if (input_path.empty()) return std::unexpected("usage: capsule import <FILE.json> [--install] [--allow-unverified]");
    fs::path p = expand_tilde(input_path, paths.home_dir);
    std::error_code ec;
    if (!fs::is_regular_file(p, ec) || fs::file_size(p, ec) > 16 * 1024 * 1024)
      return std::unexpected("import requires a regular JSON file up to 16 MiB");
    std::ifstream in(p);
    if (!in) return std::unexpected("failed to open import file: " + p.string());
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto digest = sha256_bytes({reinterpret_cast<const uint8_t*>(raw.data()), raw.size()});
    if (expected_sha && *expected_sha != digest) return std::unexpected("import file changed, review again");
    auto parsed = Json::parse(raw);
    if (!parsed || !parsed->is_object()) return std::unexpected("invalid Capsule library JSON");

    // Allow importing either a raw bundle or an envelope { data: bundle }
    const Json* bundle = parsed->find("apps") ? &(*parsed) : parsed->find("data");
    if (!bundle || !bundle->is_object()) return std::unexpected("missing 'apps' array in import bundle");

    const auto* entries = bundle->find("apps");
    if (!entries || !entries->is_array()) return std::unexpected("missing 'apps' array");
    Json review = Json::object();
    review["sha256"] = digest;
    if (const auto* settings = bundle->find("settings"); settings && settings->is_object()) {
      Json changes = Json::object();
      for (const auto key : {"auto_check_enabled", "check_interval_minutes", "move_on_integrate",
                             "keep_backup", "create_symlinks", "watch_folder", "notify_updates",
                             "auto_update_verified"})
        if (auto value = settings->find(key)) changes[key] = *value;
      review["settings"] = std::move(changes);
    }
    auto extract_import_env = [](const Json& ej) {
      std::map<std::string, std::string> out;
      if (!ej.is_object()) return out;
      for (const auto& [k, v] : ej.as_object()) {
        if (is_valid_env_key(k) && v.is_string() && v.as_string().find('\0') == std::string::npos) {
          out[k] = v.as_string();
        }
      }
      return out;
    };

    review["apps"] = Json::array();
    for (const auto& item : entries->as_array()) {
      auto id = item.get_string("id");
      if (!id || !validate_flat_id(*id)) return std::unexpected("invalid app id in bundle");
      Json info = Json::object();
      info["id"] = *id;
      auto current = db.get_app(*id);
      if (!current) return std::unexpected(current.error());
      info["installed"] = current->has_value();
      if (const auto* source = item.find("update_source")) info["source"] = *source;
      if (auto hidden = item.get_bool("hidden")) info["hidden"] = *hidden;
      if (auto fav = item.get_bool("favorite")) info["favorite"] = *fav;
      if (const auto* name = item.find("custom_name")) info["custom_name"] = *name;
      if (const auto* lp = item.find("launch_profile"); lp && lp->is_object()) {
        Json preview_prof = Json::object();
        for (const auto* key : {"args", "hidpi_scale", "wayland_hint", "custom_wrapper", "sandbox_extra_paths", "custom_wm_class"}) {
          if (auto v = lp->get_string(key)) preview_prof[key] = *v;
        }
        for (const auto* key : {"gamemode", "mangohud", "sandbox", "sandbox_net", "sandbox_strict_dev",
                                "portable_home", "extract_and_run", "manage_symlink", "autostart"}) {
          if (auto b = lp->get_bool(key)) preview_prof[key] = *b;
        }
        if (auto n = lp->get_int("autostart_delay")) preview_prof["autostart_delay"] = *n;
        if (const Json* ej = lp->find("env"); ej && ej->is_object()) {
          Json env_obj = Json::object();
          for (const auto& [k, v] : extract_import_env(*ej)) env_obj[k] = v;
          preview_prof["env"] = std::move(env_obj);
        }
        info["profile"] = std::move(preview_prof);
        if (include_launch) {
          auto local = db.get_launch_profile(*id);
          if (!local) return std::unexpected(local.error());
          bool next_sb = lp->get_bool("sandbox").value_or(local->sandbox);
          if (next_sb && !trim_ascii(lp->get_string("custom_wrapper").value_or(local->custom_wrapper)).empty())
            return std::unexpected(*id + ": Bubblewrap and a custom wrapper cannot be enabled together");
          if (next_sb && lp->get_bool("portable_home").value_or(local->portable_home))
            return std::unexpected(*id + ": Bubblewrap sandbox and portable home cannot be enabled together");
        }
      }
      review["apps"].push_back(std::move(info));
    }
    if (dry_run) {
      if (json) print_json_ok(review);
      else std::cout << review.dump() << "\n";
      return {};
    }

    if (const Json* sj = bundle->find("settings"); sj && sj->is_object()) {
      auto cur_s = db.get_settings(paths);
      if (!cur_s) return std::unexpected(cur_s.error());
      {
        Settings s = *cur_s;
        if (auto b = sj->get_bool("auto_check_enabled")) s.auto_check_enabled = *b;
        if (auto n = sj->get_int("check_interval_minutes"); n && *n >= 5) {
          s.check_interval_minutes = static_cast<uint32_t>(std::clamp<int64_t>(*n, 5, 10080));
        }
        if (auto b = sj->get_bool("move_on_integrate")) s.move_on_integrate = *b;
        if (auto b = sj->get_bool("keep_backup")) s.keep_backup = *b;
        if (auto b = sj->get_bool("create_symlinks")) s.create_symlinks = *b;
        if (auto b = sj->get_bool("watch_folder")) s.watch_folder = *b;
        if (auto b = sj->get_bool("notify_updates")) s.notify_updates = *b;
        if (auto b = sj->get_bool("auto_update_verified")) s.auto_update_verified = *b;
        if (auto ok = db.save_settings(s); !ok) return std::unexpected(ok.error());
      }
    }

    Json restored_arr = Json::array();
    Json installed_arr = Json::array();
    Json skipped_arr = Json::array();
    Json errors_arr = Json::array();

    if (const Json* apps_j = bundle->find("apps"); apps_j && apps_j->is_array()) {
      for (const auto& item : apps_j->as_array()) {
        auto id_opt = item.get_string("id");
        if (!id_opt || !validate_flat_id(*id_opt)) continue;
        std::string id = *id_opt;

        auto existing = db.get_app(id);
        bool exists_now = (existing && existing->has_value());

        if (!exists_now && do_install) {
          if (const Json* us = item.find("update_source"); us && us->is_object()) {
            auto kind_raw = us->get_string("kind");
            auto repo = us->get_string("repo");
            auto base_url = us->get_string("url");
            std::string kind = kind_raw ? to_lower_ascii(*kind_raw) : "";
            if (repo && (kind == "github" || kind == "gitlab" || kind == "codeberg" || kind == "forgejo")) {
              if (!is_valid_repo_slug(*repo, kind == "gitlab")) {
                errors_arr.push_back(id + ": invalid repository in import: " + *repo);
              } else if (base_url && !base_url->empty() && !base_url->starts_with("https://")) {
                errors_arr.push_back(id + ": update source URL in import must use https://");
              } else {
                RepoSpec spec{.kind = kind, .repo = *repo, .base_url = base_url};
              IntegrateOptions iopts;
              iopts.id_override = id;
              iopts.name_override = item.get_string("name");
              auto glob_opt = us->get_string("filename_glob");
              auto tp_opt = us->get_string("tag_prefix");
              bool pre = us->get_bool("allow_prereleases").value_or(false);
              bool unv = allow_unverified;
              auto inst = install_from_repo(
                  paths, db, spec,
                  glob_opt ? std::optional<std::string_view>(*glob_opt) : std::nullopt,
                  tp_opt ? std::optional<std::string_view>(*tp_opt) : std::nullopt,
                  pre, unv, iopts, nullptr);
                if (inst) {
                  exists_now = true;
                  installed_arr.push_back(id);
                } else {
                  errors_arr.push_back(id + ": " + inst.error());
                }
              }
            }
          }
        }

        if (!exists_now) {
          skipped_arr.push_back(id);
          continue;
        }

        auto restore = [&]() -> std::expected<void, std::string> {
          if (auto fav = item.get_bool("favorite")) {
            if (auto ok = db.set_favorite(id, *fav); !ok) return ok;
          }
          const auto* name = item.find("custom_name");
          if (name && (name->is_string() || (!merge && name->is_null()))) {
            auto ok = rename_app(paths, db, id, name->is_string() ? std::optional<std::string_view>(name->as_string()) : std::nullopt);
            if (!ok) return std::unexpected(ok.error());
          }
          if (auto hid = item.get_bool("hidden")) {
            if (auto ok = set_app_hidden(paths, db, id, *hid); !ok) return std::unexpected(ok.error());
          }
          auto lock = AppLock::acquire(paths, id);
          if (!lock) return std::unexpected(lock.error());
          if (const Json* us = item.find("update_source"); us && us->is_object()) {
            if (auto kind = us->get_string("kind")) {
              UpdateSource src;
              src.app_id = id;
              src.kind = to_lower_ascii(*kind);
              if (src.kind != "github" && src.kind != "gitlab" && src.kind != "codeberg" &&
                  src.kind != "forgejo" && src.kind != "zsync" && src.kind != "static" &&
                  src.kind != "electron-yml") {
                return std::unexpected("unsupported update source kind: " + src.kind);
              }
              src.repo = us->get_string("repo");
              src.url = us->get_string("url");
              if (src.repo && !src.repo->empty() && !is_valid_repo_slug(*src.repo, src.kind == "gitlab")) {
                return std::unexpected("invalid repository in import: " + *src.repo);
              }
              if (src.url && !src.url->empty() && !src.url->starts_with("https://")) {
                return std::unexpected("update source URL in import must use https://");
              }
              src.filename_glob = us->get_string("filename_glob");
              src.tag_prefix = us->get_string("tag_prefix");
              src.allow_prereleases = us->get_bool("allow_prereleases").value_or(false);
              src.pinned = us->get_bool("pinned").value_or(false);
              auto local = db.get_update_source(id);
              if (!local) return std::unexpected(local.error());
              src.allow_unverified = (*local && src.same_origin(**local) && (*local)->allow_unverified) ||
                                     (allow_unverified && us->get_bool("allow_unverified").value_or(false));
              if (auto ok = db.upsert_update_source(src); !ok) return ok;
            } else return std::unexpected("update source is missing its kind");
          } else if (us && us->is_null() && !merge) {
            if (auto ok = db.delete_update_source(id); !ok) return std::unexpected(ok.error());
          }

          if (const Json* lp = item.find("launch_profile"); include_launch && lp && lp->is_object()) {
            auto profile = db.get_launch_profile(id);
            if (!profile) return std::unexpected(profile.error());
            LaunchProfile prof = *profile;
            if (auto v = lp->get_string("args")) prof.args = *v;
            if (auto v = lp->get_string("hidpi_scale")) prof.hidpi_scale = *v;
            if (auto v = lp->get_string("wayland_hint")) prof.wayland_hint = *v;
            if (auto v = lp->get_string("custom_wrapper")) prof.custom_wrapper = *v;
            if (auto v = lp->get_string("sandbox_extra_paths")) prof.sandbox_extra_paths = *v;
            if (auto v = lp->get_string("custom_wm_class")) prof.custom_wm_class = sanitize_desktop_value(trim_ascii(*v));
            if (auto b = lp->get_bool("gamemode")) prof.gamemode = *b;
            if (auto b = lp->get_bool("mangohud")) prof.mangohud = *b;
            if (auto b = lp->get_bool("sandbox")) prof.sandbox = *b;
            if (auto b = lp->get_bool("sandbox_net")) prof.sandbox_net = *b;
            if (auto b = lp->get_bool("sandbox_strict_dev")) prof.sandbox_strict_dev = *b;
            if (auto b = lp->get_bool("portable_home")) prof.portable_home = *b;
            if (auto b = lp->get_bool("extract_and_run")) prof.extract_and_run = *b;
            if (auto b = lp->get_bool("manage_symlink")) prof.manage_symlink = *b;
            if (auto b = lp->get_bool("autostart")) prof.autostart = *b;
            if (auto n = lp->get_int("autostart_delay"); n && *n >= 0) {
              prof.autostart_delay = static_cast<uint32_t>(std::min<int64_t>(*n, 300));
            }
            if (const Json* ej = lp->find("env"); ej && ej->is_object()) {
              prof.env = extract_import_env(*ej);
            }
            if (prof.sandbox && !trim_ascii(prof.custom_wrapper).empty())
              return std::unexpected("Bubblewrap and a custom wrapper cannot be enabled together");
            if (prof.sandbox && prof.portable_home)
              return std::unexpected("Bubblewrap sandbox and portable home cannot be enabled together");
            if (auto ok = db.upsert_launch_profile(prof); !ok) return ok;
            auto record = db.get_app(id);
            if (!record || !*record) return std::unexpected("app missing during import");
            if (auto ok = set_app_autostart(paths, **record, prof.autostart, prof.autostart_delay); !ok) return ok;
            if (auto ok = set_cli_symlink(paths, **record, prof.manage_symlink); !ok) return ok;
            if (lp->get_string("custom_wm_class")) {
              std::error_code dec;
              if (fs::is_regular_file((*record)->desktop_path, dec)) {
                std::ifstream din((*record)->desktop_path);
                if (din) {
                  std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
                  if (auto df = DesktopFile::parse(txt); df) {
                    if (!prof.custom_wm_class.empty()) df->set("StartupWMClass", prof.custom_wm_class);
                    else if ((*record)->wm_class && !(*record)->wm_class->empty()) df->set("StartupWMClass", *(*record)->wm_class);
                    else df->remove_key("StartupWMClass");
                    if (auto ok = write_desktop((*record)->desktop_path, *df, (*record)->id); !ok) return ok;
                  }
                }
              }
            }
            if (auto ok = db.upsert_app(**record); !ok) return ok;
          }
          return {};
        };
        if (auto ok = restore(); !ok) {
          errors_arr.push_back(id + ": " + ok.error());
          continue;
        }
        restored_arr.push_back(id);
      }
    }

    Json rep = Json::object();
    rep["restored"] = restored_arr;
    rep["installed"] = installed_arr;
    rep["skipped_not_installed"] = skipped_arr;
    rep["errors"] = errors_arr;

    if (json) {
      print_json_ok(rep);
    } else {
      for (const auto& e : errors_arr.as_array()) std::cerr << "Import error: " << e.as_string() << "\n";
      if (!include_launch) std::cout << "Launch profiles skipped (use --include-launch for trusted files)\n";
      std::cout << "Import complete: " << restored_arr.as_array().size() << " configured, "
                << installed_arr.as_array().size() << " installed, "
                << skipped_arr.as_array().size() << " skipped (pass --install to download missing apps)\n";
    }
    return {};
  }

  if (cmd == "sync") {
    bool import_legacy = false, watch = false, include_launch = false, allow_unverified = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--import-legacy") import_legacy = true;
      else if (args[i] == "--watch") watch = true;
      else if (args[i] == "--include-launch") include_launch = true;
      else if (args[i] == "--allow-unverified") allow_unverified = true;
      else return std::unexpected("unknown sync option: " + args[i]);
    }
    if (watch) return watch_folder(paths, db, import_legacy, include_launch, allow_unverified);
    auto rep = sync_library(paths, db, import_legacy, include_launch, allow_unverified);
    if (!rep) return std::unexpected(rep.error());
    if (json) {
      print_json_ok(rep->to_json());
    } else {
      std::cout << "Sync complete: " << rep->added.size() << " added, "
                << rep->updated.size() << " updated, "
                << rep->missing.size() << " missing, "
                << rep->imported_legacy_sources << " legacy sources imported\n";
      for (const auto& e : rep->errors) std::cerr << "  error: " << e << "\n";
    }
    return {};
  }

  if (cmd == "settings") {
    auto s_res = db.get_settings(paths);
    if (!s_res) return std::unexpected(s_res.error());
    Settings s = *s_res;
    TokenStore tokens = load_stored_tokens(paths);
    bool mutated = false;
    bool tokens_mutated = false;
    bool interval_changed = false;
    bool auto_update_changed = false;

    auto read_stdin_bounded = [](size_t max_bytes) -> std::string {
      std::string out;
      char buf[1024];
      while (std::cin && out.size() < max_bytes) {
        std::cin.read(buf, static_cast<std::streamsize>(std::min<size_t>(sizeof(buf), max_bytes - out.size())));
        std::streamsize n = std::cin.gcount();
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
      }
      return out;
    };

    for (size_t i = 1; i < args.size(); ++i) {
      const auto& a = args[i];
      if (a == "--appimages-dir") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        s.appimages_dir = *v; mutated = true;
      } else if (a == "--github-token") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        tokens.github = v->empty() ? std::nullopt : std::optional<std::string>(*v);
        tokens_mutated = true;
      } else if (a == "--gitlab-token") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        tokens.gitlab = v->empty() ? std::nullopt : std::optional<std::string>(*v);
        tokens_mutated = true;
      } else if (a == "--github-token-stdin") {
        std::string v = trim_ascii(read_stdin_bounded(8192));
        tokens.github = v.empty() ? std::nullopt : std::optional<std::string>(std::move(v));
        tokens_mutated = true;
      } else if (a == "--gitlab-token-stdin") {
        std::string v = trim_ascii(read_stdin_bounded(8192));
        tokens.gitlab = v.empty() ? std::nullopt : std::optional<std::string>(std::move(v));
        tokens_mutated = true;
      } else if (a == "--tokens-stdin") {
        std::string raw = read_stdin_bounded(16384);
        auto parsed = Json::parse(raw);
        if (!parsed || !parsed->is_object()) {
          return std::unexpected("invalid JSON payload for --tokens-stdin");
        }
        if (auto gh = parsed->get_string("github"); gh) {
          std::string t = trim_ascii(*gh);
          tokens.github = t.empty() ? std::nullopt : std::optional<std::string>(std::move(t));
          tokens_mutated = true;
        }
        if (auto gl = parsed->get_string("gitlab"); gl) {
          std::string t = trim_ascii(*gl);
          tokens.gitlab = t.empty() ? std::nullopt : std::optional<std::string>(std::move(t));
          tokens_mutated = true;
        }
      } else if (a == "--interval") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        uint64_t n = 0;
        auto res = std::from_chars(v->data(), v->data() + v->size(), n);
        if (res.ec != std::errc{} || res.ptr != v->data() + v->size()) {
          return std::unexpected("invalid --interval value: " + *v);
        }
        uint32_t next_interval = static_cast<uint32_t>(std::clamp<uint64_t>(n, 5, 10080));
        if (next_interval != s.check_interval_minutes) interval_changed = true;
        s.check_interval_minutes = next_interval;
        mutated = true;
      } else if (a == "--auto-check" || a == "--move-on-integrate" || a == "--keep-backup" ||
                 a == "--create-symlinks" || a == "--watch-folder" || a == "--notify-updates" ||
                 a == "--auto-update-verified") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        auto b = parse_bool_flag(*v); if (!b) return std::unexpected(b.error());
        if (a == "--auto-check") s.auto_check_enabled = *b;
        else if (a == "--move-on-integrate") s.move_on_integrate = *b;
        else if (a == "--keep-backup") s.keep_backup = *b;
        else if (a == "--create-symlinks") s.create_symlinks = *b;
        else if (a == "--watch-folder") s.watch_folder = *b;
        else if (a == "--notify-updates") s.notify_updates = *b;
        else if (a == "--auto-update-verified") {
          if (s.auto_update_verified != *b) auto_update_changed = true;
          s.auto_update_verified = *b;
        }
        mutated = true;
      } else {
        return std::unexpected("unknown option for settings: " + a);
      }
    }

    if (mutated) {
      if (auto ok = db.save_settings(s); !ok) return std::unexpected(ok.error());
      if (interval_changed || auto_update_changed) {
        auto dst = systemd_daemon_status(paths, db);
        if (dst.check_timer_installed) {
          if (auto ok = install_systemd_daemon(paths, db, dst.watch_service_installed); !ok) {
            return std::unexpected(ok.error());
          }
        }
      }
    }
    if (tokens_mutated) {
      if (auto ok = save_stored_tokens(paths, tokens); !ok) return std::unexpected(ok.error());
    }
    Json out = s.to_json();
    TokenStore active = load_stored_tokens(paths);
    out["has_github_token"] = active.github.has_value();
    out["has_gitlab_token"] = active.gitlab.has_value();
    if (json) print_json_ok(out);
    else std::cout << out.dump() << "\n";
    return {};
  }

  if (cmd == "daemon") {
    std::string action = (args.size() >= 2) ? to_lower_ascii(args[1]) : "status";
    bool include_watch = false;
    for (size_t i = 2; i < args.size(); ++i) {
      if (args[i] == "--watch") include_watch = true;
      else return std::unexpected("unknown option for daemon: " + args[i]);
    }
    if (action == "status") {
      auto st = systemd_daemon_status(paths, db);
      if (json) print_json_ok(st.to_json());
      else {
        std::cout << "Units dir:     " << st.units_dir << "\n"
                  << "Check timer:   " << (st.check_timer_installed ? "installed" : "not installed")
                  << " (every " << st.interval_minutes << "m)\n"
                  << "Watch service: " << (st.watch_service_installed ? "installed" : "not installed") << "\n";
      }
      return {};
    }
    if (action == "install") {
      auto st = install_systemd_daemon(paths, db, include_watch);
      if (!st) return std::unexpected(st.error());
      if (json) print_json_ok(st->to_json());
      else std::cout << "Installed systemd user daemon units in " << st->units_dir << "\n";
      return {};
    }
    if (action == "uninstall") {
      auto st = uninstall_systemd_daemon(paths, db);
      if (!st) return std::unexpected(st.error());
      if (json) print_json_ok(st->to_json());
      else std::cout << "Removed systemd user daemon units from " << st->units_dir << "\n";
      return {};
    }
    return std::unexpected("usage: capsule daemon [status|install|uninstall] [--watch]");
  }

  if (cmd == "register-mime") {
    auto p = register_mime_handler(paths);
    if (!p) return std::unexpected(p.error());
    if (json) {
      Json o = Json::object();
      o["desktop_handler"] = p->string();
      print_json_ok(o);
    } else {
      std::cout << "Registered MIME handler at " << p->string() << "\n";
    }
    return {};
  }

  return std::unexpected("unknown command '" + cmd + "' (run `capsule --help`)");
}

} // namespace capsule
