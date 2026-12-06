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
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <unistd.h>

namespace capsule {

namespace {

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
  list [--all]                      List integrated AppImages with live running/update status
  status                            Show system and library status counts
  preview <FILE>                    Inspect an AppImage without executing it
  integrate <SOURCE> [opts]         Integrate a local .AppImage or https:// URL
  launch <TARGET> [--new-instance]  Launch app or focus its Hyprland window
  quit <TARGET>                     Gracefully stop running processes for an AppImage
  check [TARGET] [--notify]         Check for updates in parallel with ETag caching
  update [TARGET | --all] [opts]    Download, verify, and atomically update
  rollback <TARGET>                 Restore previous version backup atomically
  remove <TARGET> [--trash|--delete-file]
  source <TARGET> [opts]            Inspect or edit update source
  config <TARGET> [opts]            Inspect or edit launch profile
  sync [--import-legacy] [--watch]  Sync AppImages folder or watch via inotify
  settings [opts]                   Inspect or edit global settings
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
    if (val.find('/') == std::string::npos) return std::unexpected("expected owner/repo for " + kind);
    src.repo = val;
  } else if (kind == "zsync" || kind == "static") {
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

  // `preview` does not require opening the DB
  if (cmd == "preview") {
    if (args.size() < 2) return std::unexpected("usage: capsule preview <FILE>");
    fs::path file(args[1]);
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
      for (const auto& w : preview.warnings) std::cout << "Warning:    " << w << "\n";
    }
    return {};
  }

  auto db_res = Database::open(paths.db_path());
  if (!db_res) return std::unexpected(db_res.error());
  Database& db = *db_res;

  if (cmd == "list") {
    bool all = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--all") all = true;
    }
    auto apps = db.list_apps(all);
    if (!apps) return std::unexpected(apps.error());
    auto running_map = find_running_for_apps(*apps);

    Json arr = Json::array();
    std::vector<AppView> views;
    for (auto& app : *apps) {
      auto it = running_map.find(app.id);
      std::vector<uint32_t> pids = (it == running_map.end()) ? std::vector<uint32_t>{} : it->second;
      auto v = db.build_app_view(std::move(app), std::move(pids));
      if (!v) return std::unexpected(v.error());
      if (json) arr.push_back(v->to_json());
      views.push_back(std::move(*v));
    }

    if (json) {
      print_json_ok(arr);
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
          upd_tag = " [UPDATE -> " + av + "]";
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
    auto apps = db.list_apps(false);
    if (!apps) return std::unexpected(apps.error());
    auto running_map = find_running_for_apps(*apps);
    size_t updates = 0;
    for (const auto& a : *apps) {
      auto it = running_map.find(a.id);
      auto v = db.build_app_view(a, it == running_map.end() ? std::vector<uint32_t>{} : it->second);
      if (v && v->update_available) ++updates;
    }

    Json payload = Json::object();
    payload["total"] = static_cast<uint64_t>(apps->size());
    payload["running"] = static_cast<uint64_t>(running_map.size());
    payload["updates_available"] = static_cast<uint64_t>(updates);
    payload["fuse2_available"] = has_fuse2();
    payload["bwrap_available"] = which_in_path("bwrap").has_value();
    payload["dwarfsextract_available"] = which_in_path("dwarfsextract").has_value();
    payload["appimages_dir"] = settings->resolved_appimages_dir(paths).string();
    payload["db_path"] = paths.db_path().string();

    if (json) {
      print_json_ok(payload);
    } else {
      std::cout << "Apps: " << apps->size()
                << " | Running: " << running_map.size()
                << " | Updates: " << updates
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
      else if (a == "--no-symlink") opts.create_symlink = false;
      else if (a == "--update-source") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); update_src_spec = *v; }
      else if (a == "--glob") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); glob = *v; }
      else if (a == "--tag-prefix") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); tag_prefix = *v; }
      else if (a == "--prereleases") prereleases = true;
      else if (a == "--allow-unverified") allow_unverified = true;
      else if (source.empty()) source = a;
      else return std::unexpected("unexpected argument: " + a);
    }
    if (source.empty()) return std::unexpected("usage: capsule integrate <FILE|HTTPS_URL>");

    fs::path local_path;
    if (source.starts_with("https://") || source.starts_with("http://")) {
      if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
      auto settings = db.get_settings(paths);
      if (!settings) return std::unexpected(settings.error());
      fs::path target_dir = settings->resolved_appimages_dir(paths);
      std::error_code ec;
      fs::create_directories(target_dir, ec);

      HttpClient client;
      auto valid = client.validate_url(source);
      if (!valid) return std::unexpected(valid.error());
      std::string fname = filename_from_url(*valid);

      std::string tmpl = (target_dir / ".capsule-dl-XXXXXX").string();
      int fd = ::mkstemp(tmpl.data());
      if (fd < 0) return std::unexpected("failed to create temp file");
      ::close(fd);
      fs::path tmp_path(tmpl);
      auto dl = client.download_to_file(*valid, tmp_path, kMaxDownloadBytes, nullptr);
      if (!dl) {
        fs::remove(tmp_path, ec);
        return std::unexpected(dl.error());
      }
      fs::path final_dl = target_dir / fname;
      auto inst = atomic_install_file(tmp_path, final_dl, 0755, nullptr);
      fs::remove(tmp_path, ec);
      if (!inst) return std::unexpected(inst.error());
      local_path = final_dl;
    } else {
      local_path = fs::path(source);
    }

    auto rec = integrate_appimage(paths, db, local_path, opts);
    if (!rec) return std::unexpected(rec.error());

    if (update_src_spec) {
      auto src = parse_source_spec(rec->id, *update_src_spec);
      if (!src) return std::unexpected(src.error());
      src->filename_glob = glob;
      src->tag_prefix = tag_prefix;
      src->allow_prereleases = prereleases;
      src->allow_unverified = allow_unverified;
      if (auto ok = db.upsert_update_source(*src); !ok) return std::unexpected(ok.error());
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
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--new-instance") new_instance = true;
      else if (target.empty()) target = args[i];
      else passthrough.push_back(args[i]);
    }
    if (target.empty()) return std::unexpected("usage: capsule launch <TARGET> [--new-instance] [-- args...]");
    auto focused = launch_app(paths, db, target, new_instance, passthrough);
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
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--notify") notify = true;
      else if (!target) target = args[i];
    }
    auto res = check_updates(paths, db, target ? std::optional<std::string_view>(*target) : std::nullopt, notify);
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
        if (r.status == "update_available") {
          badge = "UPDATE " + r.current_version.value_or("?") + " -> " +
                  r.available_version.value_or("?") + " [" + r.verification.value_or("none") + "]";
        } else if (r.status == "not_modified") {
          badge = "up to date (304 cached)";
        } else if (r.status == "up_to_date") {
          badge = "up to date";
        } else if (r.status == "error") {
          badge = "ERROR: " + r.error.value_or("unknown");
        }
        std::printf("%-24s %s\n", r.app_id.c_str(), badge.c_str());
      }
    }
    return {};
  }

  if (cmd == "update") {
    std::optional<std::string> target;
    bool all = false, allow_unverified = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--all") all = true;
      else if (args[i] == "--allow-unverified") allow_unverified = true;
      else if (!target) target = args[i];
    }

    std::vector<std::string> targets;
    if (all) {
      auto apps = db.list_apps(false);
      if (!apps) return std::unexpected(apps.error());
      for (auto& a : *apps) {
        auto v = db.build_app_view(a, {});
        if (v && v->update_available) targets.push_back(v->app.id);
      }
    } else if (target) {
      targets.push_back(*target);
    } else {
      return std::unexpected("specify an app target or pass --all");
    }

    Json updated_arr = Json::array();
    Json failures_arr = Json::array();
    std::string first_err;
    size_t ok_count = 0;

    for (const auto& t : targets) {
      auto res = apply_update(paths, db, t, allow_unverified, [&](const UpdateProgressEvent& ev) {
        if (json) {
          std::cout << ev.to_json().dump() << std::endl;
        } else if (ev.event == "stage" && ev.message) {
          std::cerr << "[" << ev.app_id << "] " << *ev.message << "\n";
        }
      });
      if (res) {
        ++ok_count;
        updated_arr.push_back(res->to_json());
        if (!json) {
          std::cout << "Updated " << res->name << " -> " << res->new_version.value_or("latest")
                    << " [" << res->verification << "]";
          if (res->used_delta) {
            std::cout << " (zsync delta: reused " << (res->reused_bytes / 1024)
                      << " KiB, downloaded " << (res->downloaded_bytes / 1024) << " KiB)";
          }
          std::cout << "\n";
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

    if (json) {
      Json out = Json::object();
      out["updated"] = std::move(updated_arr);
      out["failures"] = std::move(failures_arr);
      print_json_ok(out);
    }
    if (!first_err.empty() && ok_count == 0) return std::unexpected("update failed: " + first_err);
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
    bool trash = false, del = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--trash") trash = true;
      else if (args[i] == "--delete-file") del = true;
      else if (target.empty()) target = args[i];
    }
    if (target.empty()) return std::unexpected("usage: capsule remove <TARGET> [--trash|--delete-file]");
    if (trash && del) return std::unexpected("--trash and --delete-file are mutually exclusive");
    auto rec = remove_app(paths, db, target, del, trash);
    if (!rec) return std::unexpected(rec.error());
    if (json) {
      Json o = Json::object();
      o["removed"] = rec->id;
      o["name"] = rec->name;
      o["trashed"] = trash;
      o["deleted_file"] = del;
      print_json_ok(o);
    } else {
      std::cout << "Removed " << rec->name << " (" << rec->id << ")\n";
    }
    return {};
  }

  if (cmd == "source") {
    if (args.size() < 2) return std::unexpected("usage: capsule source <TARGET> [options]");
    std::string target = args[1];
    auto app = db.find_app_by_target(target);
    if (!app) return std::unexpected(app.error());
    if (!*app) return std::unexpected("AppImage '" + target + "' not found");

    bool clear = false, mutated = false;
    std::optional<std::string> kind, repo, url, glob, tag_prefix;
    std::optional<bool> prereleases, allow_unverified;

    for (size_t i = 2; i < args.size(); ++i) {
      const auto& a = args[i];
      if (a == "--clear") clear = true;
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
      } else {
        return std::unexpected("unknown option for source: " + a);
      }
    }

    if (clear) {
      (void)db.delete_update_source((*app)->id);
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

    if (mutated) {
      auto cur = db.get_update_source((*app)->id);
      if (!cur) return std::unexpected(cur.error());
      UpdateSource src = cur->value_or(UpdateSource{.app_id = (*app)->id, .kind = "github"});
      if (kind) src.kind = to_lower_ascii(*kind);
      if (repo) src.repo = repo->empty() ? std::nullopt : repo;
      if (url) src.url = url->empty() ? std::nullopt : url;
      if (glob) src.filename_glob = glob->empty() ? std::nullopt : glob;
      if (tag_prefix) src.tag_prefix = tag_prefix->empty() ? std::nullopt : tag_prefix;
      if (prereleases) src.allow_prereleases = *prereleases;
      if (allow_unverified) src.allow_unverified = *allow_unverified;
      src.etag.reset();
      src.last_error.reset();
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

    auto prof_res = db.get_launch_profile((*app)->id);
    if (!prof_res) return std::unexpected(prof_res.error());
    LaunchProfile prof = *prof_res;
    bool mutated = false;

    for (size_t i = 2; i < args.size(); ++i) {
      const auto& a = args[i];
      if (a == "--args") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); prof.args = *v; mutated = true; }
      else if (a == "--env") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        size_t eq = v->find('=');
        if (eq == std::string::npos || eq == 0) return std::unexpected("invalid --env (expected KEY=VALUE)");
        prof.env[v->substr(0, eq)] = v->substr(eq + 1);
        mutated = true;
      } else if (a == "--unset-env") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        prof.env.erase(*v);
        mutated = true;
      } else if (a == "--hidpi") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); prof.hidpi_scale = *v; mutated = true; }
      else if (a == "--wayland") { auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error()); prof.wayland_hint = *v; mutated = true; }
      else if (a == "--gamemode" || a == "--mangohud" || a == "--sandbox" ||
               a == "--extract-and-run" || a == "--symlink") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        auto b = parse_bool_flag(*v); if (!b) return std::unexpected(b.error());
        if (a == "--gamemode") prof.gamemode = *b;
        else if (a == "--mangohud") prof.mangohud = *b;
        else if (a == "--sandbox") prof.sandbox = *b;
        else if (a == "--extract-and-run") prof.extract_and_run = *b;
        else if (a == "--symlink") prof.manage_symlink = *b;
        mutated = true;
      } else {
        return std::unexpected("unknown option for config: " + a);
      }
    }

    if (mutated) {
      if (auto ok = db.upsert_launch_profile(prof); !ok) return std::unexpected(ok.error());
    }
    if (json) print_json_ok(prof.to_json());
    else std::cout << prof.to_json().dump() << "\n";
    return {};
  }

  if (cmd == "sync") {
    bool import_legacy = false, watch = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--import-legacy") import_legacy = true;
      else if (args[i] == "--watch") watch = true;
    }
    auto rep = sync_library(paths, db, import_legacy);
    if (!rep) return std::unexpected(rep.error());
    if (watch) return watch_folder(paths, db);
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
    bool mutated = false;

    for (size_t i = 1; i < args.size(); ++i) {
      const auto& a = args[i];
      if (a == "--appimages-dir") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        s.appimages_dir = *v; mutated = true;
      } else if (a == "--interval") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        try {
          uint32_t n = static_cast<uint32_t>(std::stoul(*v));
          s.check_interval_minutes = std::clamp(n, 5u, 10080u);
          mutated = true;
        } catch (...) {
          return std::unexpected("invalid --interval value: " + *v);
        }
      } else if (a == "--auto-check" || a == "--move-on-integrate" || a == "--keep-backup" ||
                 a == "--create-symlinks" || a == "--watch-folder" || a == "--notify-updates") {
        auto v = need_val(args, i, a); if (!v) return std::unexpected(v.error());
        auto b = parse_bool_flag(*v); if (!b) return std::unexpected(b.error());
        if (a == "--auto-check") s.auto_check_enabled = *b;
        else if (a == "--move-on-integrate") s.move_on_integrate = *b;
        else if (a == "--keep-backup") s.keep_backup = *b;
        else if (a == "--create-symlinks") s.create_symlinks = *b;
        else if (a == "--watch-folder") s.watch_folder = *b;
        else if (a == "--notify-updates") s.notify_updates = *b;
        mutated = true;
      } else {
        return std::unexpected("unknown option for settings: " + a);
      }
    }

    if (mutated) {
      if (auto ok = db.save_settings(s); !ok) return std::unexpected(ok.error());
    }
    if (json) print_json_ok(s.to_json());
    else std::cout << s.to_json().dump() << "\n";
    return {};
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
