#include "cli.hpp"
#include "db.hpp"
#include "desktop.hpp"
#include "elf.hpp"
#include "extract.hpp"
#include "icon.hpp"
#include "install.hpp"
#include "json.hpp"
#include "launch.hpp"
#include "net.hpp"
#include "paths.hpp"
#include "procs.hpp"
#include "squashfs.hpp"
#include "updater.hpp"
#include "zsync.hpp"

#include <arpa/inet.h>
#include <future>
#include <poll.h>
#include <cassert>
#include <cstring>
#include <fstream>
#include <iostream>
#include <netinet/in.h>
#include <sqlite3.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <zlib.h>

using namespace capsule;

namespace {

int g_passed = 0;
int g_failed = 0;

#define TEST_CASE(name) \
  void test_##name(); \
  struct Reg_##name { \
    Reg_##name() { \
      std::cout << "  [RUN ] " #name << std::flush; \
      try { \
        test_##name(); \
        std::cout << " -> OK\n"; \
        ++g_passed; \
      } catch (const std::exception& e) { \
        std::cout << " -> FAIL: " << e.what() << "\n"; \
        ++g_failed; \
      } \
    } \
  }; \
  void test_##name()

void expect(bool cond, const char* expr, int line) {
  if (!cond) {
    throw std::runtime_error(std::string("assertion failed at line ") + std::to_string(line) + ": " + expr);
  }
}

#define EXPECT(x) expect((x), #x, __LINE__)

struct TempDir {
  fs::path path;
  TempDir() {
    std::string tmpl = (fs::temp_directory_path() / "capsule-test-XXXXXX").string();
    char* p = ::mkdtemp(tmpl.data());
    EXPECT(p != nullptr);
    path = fs::path(p);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write_synthetic_elf64(const fs::path& path,
                           std::array<uint8_t, 3> ai_magic,
                           std::string_view payload_magic,
                           std::optional<std::string_view> upd_info) {
  std::ofstream f(path, std::ios::binary);
  std::string shstrtab("\0.shstrtab\0.upd_info\0", 21);
  std::string upd = upd_info ? std::string(*upd_info) : "";

  uint64_t shstr_off = 64;
  uint64_t upd_off = shstr_off + shstrtab.size();
  uint64_t shoff = upd_off + upd.size();
  uint16_t shnum = upd_info ? 3 : 2;

  std::array<uint8_t, 64> hdr{};
  hdr[0] = 0x7F; hdr[1] = 'E'; hdr[2] = 'L'; hdr[3] = 'F';
  hdr[4] = 2; // ELF64
  hdr[5] = 1; // LE
  hdr[6] = 1;
  hdr[8] = ai_magic[0]; hdr[9] = ai_magic[1]; hdr[10] = ai_magic[2];
  uint16_t em = 62; // x86_64
  std::memcpy(hdr.data() + 18, &em, 2);
  std::memcpy(hdr.data() + 40, &shoff, 8);
  uint16_t shent = 64;
  std::memcpy(hdr.data() + 58, &shent, 2);
  std::memcpy(hdr.data() + 60, &shnum, 2);
  uint16_t shstrndx = 1;
  std::memcpy(hdr.data() + 62, &shstrndx, 2);

  f.write(reinterpret_cast<const char*>(hdr.data()), 64);
  f.write(shstrtab.data(), static_cast<std::streamsize>(shstrtab.size()));
  if (!upd.empty()) f.write(upd.data(), static_cast<std::streamsize>(upd.size()));

  std::array<uint8_t, 64> zero{};
  f.write(reinterpret_cast<const char*>(zero.data()), 64);

  std::array<uint8_t, 64> sh1{};
  uint32_t n1 = 1;
  uint64_t s1 = shstrtab.size();
  std::memcpy(sh1.data(), &n1, 4);
  std::memcpy(sh1.data() + 24, &shstr_off, 8);
  std::memcpy(sh1.data() + 32, &s1, 8);
  f.write(reinterpret_cast<const char*>(sh1.data()), 64);

  if (upd_info) {
    std::array<uint8_t, 64> sh2{};
    uint32_t n2 = 11;
    uint64_t s2 = upd.size();
    std::memcpy(sh2.data(), &n2, 4);
    std::memcpy(sh2.data() + 24, &upd_off, 8);
    std::memcpy(sh2.data() + 32, &s2, 8);
    f.write(reinterpret_cast<const char*>(sh2.data()), 64);
  }

  f.write(payload_magic.data(), static_cast<std::streamsize>(payload_magic.size()));
  f.write(reinterpret_cast<const char*>(zero.data()), 32);
}

std::vector<uint8_t> build_png_chunk(const char type[4], std::span<const uint8_t> data) {
  std::vector<uint8_t> out;
  uint32_t len = static_cast<uint32_t>(data.size());
  out.push_back(static_cast<uint8_t>((len >> 24) & 0xFF));
  out.push_back(static_cast<uint8_t>((len >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>(len & 0xFF));
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data.begin(), data.end());

  uLong crc = ::crc32(0L, Z_NULL, 0);
  crc = ::crc32(crc, reinterpret_cast<const Bytef*>(out.data() + 4), static_cast<uInt>(4 + data.size()));
  uint32_t c = static_cast<uint32_t>(crc);
  out.push_back(static_cast<uint8_t>((c >> 24) & 0xFF));
  out.push_back(static_cast<uint8_t>((c >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((c >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>(c & 0xFF));
  return out;
}

std::vector<uint8_t> make_minimal_png(uint32_t w, uint32_t h, bool with_text) {
  std::vector<uint8_t> png = {137, 80, 78, 71, 13, 10, 26, 10};
  std::array<uint8_t, 13> ihdr{};
  ihdr[0] = static_cast<uint8_t>(w >> 24); ihdr[1] = static_cast<uint8_t>(w >> 16);
  ihdr[2] = static_cast<uint8_t>(w >> 8); ihdr[3] = static_cast<uint8_t>(w);
  ihdr[4] = static_cast<uint8_t>(h >> 24); ihdr[5] = static_cast<uint8_t>(h >> 16);
  ihdr[6] = static_cast<uint8_t>(h >> 8); ihdr[7] = static_cast<uint8_t>(h);
  ihdr[8] = 8; ihdr[9] = 6;
  auto c_ihdr = build_png_chunk("IHDR", ihdr);
  png.insert(png.end(), c_ihdr.begin(), c_ihdr.end());
  if (with_text) {
    const uint8_t txt[] = "Comment\0evil";
    auto c_txt = build_png_chunk("tEXt", std::span<const uint8_t>(txt, sizeof(txt) - 1));
    png.insert(png.end(), c_txt.begin(), c_txt.end());
  }
  const uint8_t idat[] = {0x78, 0x9C, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};
  auto c_idat = build_png_chunk("IDAT", idat);
  png.insert(png.end(), c_idat.begin(), c_idat.end());
  auto c_iend = build_png_chunk("IEND", {});
  png.insert(png.end(), c_iend.begin(), c_iend.end());
  return png;
}

TEST_CASE(json_roundtrip_and_depth_limit) {
  auto parsed = Json::parse(R"({"name":"Capsule","count":13,"ok":true,"arr":[1,null,"a\nb"]})");
  EXPECT(parsed.has_value());
  EXPECT(parsed->get_string("name") == "Capsule");
  EXPECT(parsed->get_int("count") == 13);
  EXPECT(parsed->get_bool("ok") == true);
  std::string dumped = parsed->dump();
  auto reparsed = Json::parse(dumped);
  EXPECT(reparsed.has_value());

  std::string deep(100, '[');
  deep.append(100, ']');
  EXPECT(!Json::parse(deep).has_value());
}

TEST_CASE(paths_slugify_and_validation) {
  EXPECT(slugify("T3 Code (Beta)") == "t3-code-beta");
  EXPECT(slugify("///") == "app");
  EXPECT(friendly_name_from_filename("/tmp/EpicGamesLauncher-x86_64.AppImage") == "EpicGamesLauncher");
  EXPECT(validate_flat_id("goverlay").has_value());
  EXPECT(validate_flat_id("com.ente.auth").has_value());
  EXPECT(!validate_flat_id("../evil").has_value());
  EXPECT(!validate_flat_id("a/b").has_value());
  EXPECT(!validate_flat_id("..").has_value());
  EXPECT(glob_match_ci("*x86_64*.appimage", "MyApp-1.2-x86_64.AppImage"));
}

TEST_CASE(elf_detection_and_upd_info) {
  TempDir tmp;
  fs::path sq = tmp.path / "sq.AppImage";
  write_synthetic_elf64(sq, {0x41, 0x49, 0x02}, "hsqs",
                        "gh-releases-zsync|owner|repo|latest|app-*x86_64.AppImage.zsync");
  auto info = inspect_appimage(sq);
  EXPECT(info.has_value());
  EXPECT(info->format == AppImageFormat::Type2Squashfs);
  EXPECT(info->arch == AppImageArch::X86_64);
  EXPECT(info->parsed_upd_info.has_value());
  EXPECT(info->parsed_upd_info->owner == "owner");
  EXPECT(info->parsed_upd_info->repo == "repo");

  fs::path dw = tmp.path / "dw.AppImage";
  write_synthetic_elf64(dw, {0x41, 0x49, 0x02}, "DWARFS\x02\x05", std::nullopt);
  EXPECT(inspect_appimage(dw)->format == AppImageFormat::Type2Dwarfs);

  fs::path ml = tmp.path / "ml.AppImage";
  write_synthetic_elf64(ml, {0, 0, 0}, "DWARFS\x02\x05", std::nullopt);
  EXPECT(inspect_appimage(ml)->format == AppImageFormat::MagiclessDwarfs);
}

TEST_CASE(desktop_preserves_localized_and_sanitizes) {
  std::string src =
      "[Desktop Entry]\n"
      "Name=My App\n"
      "Name[pt_BR]=Meu App\n"
      "Exec=AppRun --flag %U\n"
      "Icon=my-app\n"
      "\n"
      "[Desktop Action new-window]\n"
      "Name=New Window\n"
      "Exec=AppRun --new-window\n";
  auto df = DesktopFile::parse(src);
  EXPECT(df.has_value());
  EXPECT(df->get("Name[pt_BR]") == "Meu App");
  df->rewrite_for_capsule("/home/u/.local/bin/capsule", "my-app",
                          "/home/u/AppImages/my-app.AppImage",
                          fs::path("/home/u/.local/state/capsule/icons/my-app.png"),
                          std::nullopt);
  std::string rendered = df->render();
  EXPECT(rendered.find("Name[pt_BR]=Meu App") != std::string::npos);
  EXPECT(rendered.find("Exec=/home/u/.local/bin/capsule launch my-app -- %U") != std::string::npos);
  EXPECT(rendered.find("launch --new-instance my-app -- --new-window") != std::string::npos);

  auto evil = DesktopFile::synthetic("Evil\nExec=rm -rf /\r", "evil");
  EXPECT(evil.render().find("\nExec=rm -rf") == std::string::npos);
}

TEST_CASE(icon_png_and_svg_sanitization) {
  auto valid_png = make_minimal_png(64, 64, true);
  auto san_png = sanitize_icon(valid_png);
  EXPECT(san_png.has_value());
  EXPECT(san_png->kind == IconKind::Png);
  std::string_view png_sv(reinterpret_cast<const char*>(san_png->bytes.data()), san_png->bytes.size());
  EXPECT(png_sv.find("tEXt") == std::string_view::npos);

  auto huge_png = make_minimal_png(9999, 64, false);
  EXPECT(!sanitize_icon(huge_png).has_value());

  std::string dirty_svg =
      R"SVG(<svg xmlns="http://www.w3.org/2000/svg" onload="alert(1)"><script>evil()</script><defs><linearGradient id="g"/></defs><image xlink:href="https://evil.example/a.png"/><rect fill="url(#g)" stroke="url(https://evil.example/s)" onclick="bad()"/></svg>)SVG";
  auto san_svg = sanitize_icon(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t*>(dirty_svg.data()), dirty_svg.size()));
  EXPECT(san_svg.has_value());
  EXPECT(san_svg->kind == IconKind::Svg);
  std::string clean(san_svg->bytes.begin(), san_svg->bytes.end());
  EXPECT(clean.find("<script") == std::string::npos);
  EXPECT(clean.find("onload") == std::string::npos);
  EXPECT(clean.find("onclick") == std::string::npos);
  EXPECT(clean.find("evil.example") == std::string::npos);
  EXPECT(clean.find("url(#g)") != std::string::npos);

  std::string xxe = R"(<!DOCTYPE svg [<!ENTITY xxe SYSTEM "file:///etc/passwd">]><svg>&xxe;</svg>)";
  EXPECT(!sanitize_icon(std::span<const uint8_t>(
             reinterpret_cast<const uint8_t*>(xxe.data()), xxe.size())).has_value());

  // Quoted '>' in an attribute must not terminate tag parsing before stripping event handlers
  std::string quoted_gt =
      R"SVG(<svg xmlns="http://www.w3.org/2000/svg"><rect title="a>b" onload="evil()" href = "https://evil.example/x.png" width="10" height="10"/></svg>)SVG";
  auto san_gt = sanitize_icon(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t*>(quoted_gt.data()), quoted_gt.size()));
  EXPECT(san_gt.has_value());
  std::string clean_gt(san_gt->bytes.begin(), san_gt->bytes.end());
  EXPECT(clean_gt.find("onload") == std::string::npos);
  EXPECT(clean_gt.find("evil.example") == std::string::npos);

  // CSS @import in <style> must be rejected
  std::string css_import =
      R"SVG(<svg xmlns="http://www.w3.org/2000/svg"><style>@import url("https://evil.example/a.css");</style></svg>)SVG";
  EXPECT(!sanitize_icon(std::span<const uint8_t>(
             reinterpret_cast<const uint8_t*>(css_import.data()), css_import.size())).has_value());
}

TEST_CASE(squashfs_symlink_escape_blocked) {
  EXPECT(resolve_internal_symlink("/.DirIcon", "usr/share/icons/app.png") == "/usr/share/icons/app.png");
  EXPECT(resolve_internal_symlink("/usr/bin/link", "../share/app.desktop") == "/usr/share/app.desktop");
  EXPECT(!resolve_internal_symlink("/.DirIcon", "../../etc/passwd").has_value());
}

TEST_CASE(ssrf_blocks_private_and_http) {
  EXPECT(!validate_url_policy("http://example.com/a.AppImage", false).has_value());
  EXPECT(!validate_url_policy("https://127.0.0.1/a.AppImage", false).has_value());
  EXPECT(!validate_url_policy("https://10.0.0.1/a.AppImage", false).has_value());
  EXPECT(!validate_url_policy("https://169.254.169.254/latest", false).has_value());
  EXPECT(!validate_url_policy("https://100.64.0.5/internal", false).has_value());
  EXPECT(!validate_url_policy("https://[::1]/a.AppImage", false).has_value());
  EXPECT(!validate_url_policy("https://user:pass@github.com/a", false).has_value());
  EXPECT(!validate_url_policy("https://localhost/a", false).has_value());
  // IPv6 transition/embedded private IPv4 ranges (NAT64, 6to4, IPv4-compatible)
  EXPECT(!validate_url_policy("https://[64:ff9b::127.0.0.1]/a.AppImage", false).has_value());
  EXPECT(!validate_url_policy("https://[2002:7f00:0001::1]/a.AppImage", false).has_value());
  EXPECT(!validate_url_policy("https://[::127.0.0.1]/a.AppImage", false).has_value());
  EXPECT(validate_url_policy("https://1.1.1.1/a.AppImage", false).has_value());
}

TEST_CASE(md4_and_zsync_delta_reuse) {
  EXPECT(hex_encode(md4({})) == "31d6cfe0d16ae931b73c59d7e0c089c0");
  const uint8_t a_b[] = {'a'};
  EXPECT(hex_encode(md4(a_b)) == "bde52cb31de33e46245e05fbdbd6fb24");
  const uint8_t abc[] = {'a', 'b', 'c'};
  EXPECT(hex_encode(md4(abc)) == "a448017aaf21d8525fc10ae87aa6729d");

  // Spin up loopback HTTP 206 Range server to test pure-C++ zsync block reuse end-to-end
  int srv_fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (srv_fd < 0) return;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(srv_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(srv_fd, 4) != 0) {
    ::close(srv_fd);
    return;
  }
  socklen_t alen = sizeof(addr);
  ::getsockname(srv_fd, reinterpret_cast<sockaddr*>(&addr), &alen);
  uint16_t port = ntohs(addr.sin_port);

  constexpr size_t kBs = 2048;
  std::vector<uint8_t> seed_data(kBs * 4);
  for (size_t i = 0; i < seed_data.size(); ++i) seed_data[i] = static_cast<uint8_t>((i * 31 + 7) % 251);
  // Independent zsyncmake 0.6.6 fixture: -b 2048, Hash-Lengths 1,2,5.
  const std::string table = "d91cda728e3a21a4c0ddf89a2eda77bea0b019c8d79109acace5cfea";
  for (size_t i = 0; i < 4; ++i) {
    std::span<const uint8_t> block(seed_data.data() + i * kBs, kBs);
    EXPECT(zsync_rsum(block, 2) == std::stoul(table.substr(i*14, 4), nullptr, 16));
    EXPECT(hex_encode(md4(block)).substr(0, 10) == table.substr(i*14+4, 10));
  }
  std::vector<uint8_t> target_data = seed_data;
  for (size_t i = kBs * 2; i < kBs * 3; ++i) target_data[i] ^= 0x5Au;

  std::string target_sha1 = sha1_bytes(target_data);
  std::string base_url = "http://127.0.0.1:" + std::to_string(port) + "/";
  std::string hdr = "zsync: 0.6.2\nFilename: app.AppImage\nBlocksize: " + std::to_string(kBs) +
                    "\nLength: " + std::to_string(target_data.size()) +
                    "\nHash-Lengths: 1,2,8\nURL: " + base_url + "app.AppImage\nSHA-1: " + target_sha1 + "\n\n";
  std::vector<uint8_t> ctrl_raw(hdr.begin(), hdr.end());
  for (size_t blk = 0; blk < 4; ++blk) {
    std::span<const uint8_t> sp(target_data.data() + blk * kBs, kBs);
    uint32_t rs = zsync_rsum(sp, 2);
    ctrl_raw.push_back(static_cast<uint8_t>((rs >> 8) & 0xFF));
    ctrl_raw.push_back(static_cast<uint8_t>(rs & 0xFF));
    auto h = md4(sp);
    ctrl_raw.insert(ctrl_raw.end(), h.begin(), h.begin() + 8);
  }

  std::thread server([srv_fd, target_data]() {
    int cfd = ::accept(srv_fd, nullptr, nullptr);
    if (cfd >= 0) {
      std::string req;
      char buf[1024];
      while (req.find("\r\n\r\n") == std::string::npos) {
        ssize_t n = ::read(cfd, buf, sizeof(buf));
        if (n <= 0) break;
        req.append(buf, static_cast<size_t>(n));
      }
      size_t rpos = to_lower_ascii(req).find("range: bytes=");
      if (rpos != std::string::npos) {
        size_t eol = req.find("\r\n", rpos);
        std::string spec = req.substr(rpos + 13, eol - (rpos + 13));
        size_t dash = spec.find('-');
        size_t s = std::stoull(spec.substr(0, dash));
        size_t e = std::stoull(spec.substr(dash + 1));
        size_t len = e - s + 1;
        std::string resp = "HTTP/1.1 206 Partial Content\r\nContent-Length: " + std::to_string(len) +
                           "\r\nContent-Range: bytes " + std::to_string(s) + "-" + std::to_string(e) + "/" +
                           std::to_string(target_data.size()) + "\r\nConnection: close\r\n\r\n";
        (void)::write(cfd, resp.data(), resp.size());
        (void)::write(cfd, target_data.data() + s, len);
      }
      ::close(cfd);
    }
    ::close(srv_fd);
  });

  TempDir tmp;
  fs::path seed_path = tmp.path / "seed.AppImage";
  fs::path dest_path = tmp.path / "dest.AppImage";
  {
    std::ofstream sf(seed_path, std::ios::binary);
    sf.write(reinterpret_cast<const char*>(seed_data.data()), static_cast<std::streamsize>(seed_data.size()));
  }

  auto ctrl = parse_zsync(ctrl_raw, base_url + "app.AppImage.zsync");
  EXPECT(ctrl.has_value());
  HttpClient client(/*allow_local_http=*/true);
  auto report = download_with_zsync(client, *ctrl, seed_path, dest_path, nullptr);
  server.join();

  EXPECT(report.has_value());
  EXPECT(report->used_delta);
  EXPECT(report->reused_bytes == kBs * 3);
  EXPECT(report->downloaded_bytes == kBs);
  EXPECT(report->summary.sha1 == target_sha1);
}

TEST_CASE(updater_arch_and_sha256sums) {
  std::vector<ReleaseAssetCandidate> assets = {
      {"ente-auth-arm64.AppImage", "https://example.com/arm64", 100, std::nullopt},
      {"ente-auth-x86_64.AppImage", "https://example.com/x64", 120, std::nullopt},
  };
  auto idx = pick_best_asset_index(assets, "*ente-auth*", AppImageArch::X86_64);
  EXPECT(idx.has_value() && *idx == 1);

  std::string sums =
      "deadbeefdeadbeefdeadbeefdeadbeefdeadbeefdeadbeefdeadbeefdeadbeef  other.AppImage\n"
      "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef *MyApp-x86_64.AppImage\n";
  EXPECT(parse_sha256sums_for_file(sums, "MyApp-x86_64.AppImage") ==
         "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
  EXPECT(normalize_version("auth-v4.4.27", "auth-v") == normalize_version("4.4.27", "auth-v"));
}

TEST_CASE(sqlite_cli_lifecycle_rollback_trash_and_symlink_safety) {
  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  EXPECT(paths.ensure_dirs().has_value());
  fs::create_directories(paths.default_appimages_dir);

  // Place a real binary in bin_dir to verify symlink manager never clobbers it
  fs::path real_bin = paths.bin_dir / "goverlay";
  {
    std::ofstream bf(real_bin);
    bf << "#!/bin/sh\necho keep-me\n";
  }

  fs::path gov = paths.default_appimages_dir / "goverlay.AppImage";
  write_synthetic_elf64(gov, {0x41, 0x49, 0x02}, "DWARFS\x02\x05payload-v1", std::nullopt);

  bool json_mode = false;
  EXPECT(run_cli({"sync"}, paths, json_mode).has_value());

  auto db = Database::open(paths.db_path());
  EXPECT(db.has_value());
  auto app = db->get_app("goverlay");
  EXPECT(app.has_value() && app->has_value());
  EXPECT((*app)->format == "type2-dwarfs");

  EXPECT(!fs::is_symlink(real_bin));
  EXPECT(!(*app)->symlink_path.has_value());

  EXPECT(run_cli({"source", "goverlay", "--kind", "github", "--repo", "benjamimgois/goverlay", "--prereleases", "true"}, paths, json_mode).has_value());
  auto src = db->get_update_source("goverlay");
  EXPECT(src.has_value() && src->has_value());
  EXPECT((*src)->repo == "benjamimgois/goverlay");
  EXPECT((*src)->allow_prereleases);
  EXPECT(!(*src)->allow_unverified);
  EXPECT(db->get_launch_profile("goverlay")->args.empty());

  // Persistent notification dedupe
  EXPECT(db->mark_notified("goverlay", "1.2.0").has_value());
  EXPECT(db->get_update_source("goverlay")->value().notified_version == "1.2.0");

  // CLI config + source + settings
  EXPECT(run_cli({"config", "goverlay", "--gamemode", "true", "--env", "FOO=bar", "--wayland", "wayland"}, paths, json_mode).has_value());
  auto prof = db->get_launch_profile("goverlay");
  EXPECT(prof->gamemode && prof->env["FOO"] == "bar" && prof->wayland_hint == "wayland");

  EXPECT(run_cli({"source", "goverlay", "--tag-prefix", "nightly-"}, paths, json_mode).has_value());
  EXPECT(db->get_update_source("goverlay")->value().tag_prefix == "nightly-");

  EXPECT(run_cli({"settings", "--interval", "120"}, paths, json_mode).has_value());
  EXPECT(db->get_settings(paths)->check_interval_minutes == 120);

  // Simulate backup & rollback
  auto bp = paths.backup_path_for("goverlay");
  fs::copy_file((*app)->file_path, *bp);
  AppRecord updated = **app;
  updated.version = "2.0.0";
  updated.backup_path = bp->string();
  updated.backup_version = "1.0.0";
  updated.backup_sha256 = (*app)->sha256;
  EXPECT(db->upsert_app(updated).has_value());

  auto restored = rollback_app(paths, *db, "goverlay");
  EXPECT(restored.has_value() && restored->version == "1.0.0" && !restored->backup_path.has_value());

  // Remove to FreeDesktop Trash
  EXPECT(run_cli({"remove", "goverlay", "--trash"}, paths, json_mode).has_value());
  EXPECT(!fs::exists(gov));
  EXPECT(fs::is_regular_file(paths.trash_dir / "files/goverlay.AppImage"));
  EXPECT(fs::is_regular_file(paths.trash_dir / "info/goverlay.AppImage.trashinfo"));
  EXPECT(!db->get_app("goverlay")->has_value());
}

TEST_CASE(launch_word_splitting_and_procs) {
  auto words = split_shell_words("--flag \"hello world\" 'single' plain");
  EXPECT(words.size() == 4 && words[1] == "hello world" && words[2] == "single");
  EXPECT(find_running_pids("/nonexistent/definitely-not-running.AppImage").empty());
}

TEST_CASE(repo_input_parser) {
  auto gh1 = parse_repo_input("https://github.com/Vysp3r/ProtonPlus");
  EXPECT(gh1.has_value() && gh1->kind == "github" && gh1->repo == "Vysp3r/ProtonPlus");

  auto gh2 = parse_repo_input("https://github.com/ente-io/ente/releases");
  EXPECT(gh2.has_value() && gh2->kind == "github" && gh2->repo == "ente-io/ente");

  auto gh3 = parse_repo_input("Vysp3r/ProtonPlus");
  EXPECT(gh3.has_value() && gh3->kind == "github" && gh3->repo == "Vysp3r/ProtonPlus");

  auto gl = parse_repo_input("https://gitlab.com/group/project.git");
  EXPECT(gl.has_value() && gl->kind == "gitlab" && gl->repo == "group/project");

  auto cb = parse_repo_input("https://codeberg.org/owner/repo");
  EXPECT(cb.has_value() && cb->kind == "codeberg" && cb->repo == "owner/repo");

  // Direct AppImage download URLs, local paths & malformed repo slugs must NOT match
  EXPECT(!parse_repo_input("https://github.com/a/b/releases/download/v1/app.AppImage").has_value());
  EXPECT(!parse_repo_input("/home/user/Downloads/app.AppImage").has_value());
  EXPECT(!parse_repo_input("./app.AppImage").has_value());
  EXPECT(!parse_repo_input("github:../evil").has_value());
  EXPECT(!parse_repo_input("github:owner/repo?foo=bar").has_value());
  EXPECT(!parse_repo_input("gitlab:group/../escape").has_value());
  EXPECT(is_valid_repo_slug("owner/repo", false));
  EXPECT(is_valid_repo_slug("group/sub/repo", true));
  EXPECT(!is_valid_repo_slug("group/sub/repo", false));
  EXPECT(!is_valid_repo_slug("owner/..", false));
  EXPECT(!is_valid_repo_slug("owner/repo#frag", false));
}

TEST_CASE(v02_favorites_autostart_icon_cleanup_and_export_import) {
  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  EXPECT(paths.ensure_dirs().has_value());
  fs::create_directories(paths.default_appimages_dir);

  fs::path a_file = paths.default_appimages_dir / "alpha.AppImage";
  fs::path z_file = paths.default_appimages_dir / "zeta.AppImage";
  write_synthetic_elf64(a_file, {0x41, 0x49, 0x02}, "DWARFS\x02\x05a", std::nullopt);
  write_synthetic_elf64(z_file, {0x41, 0x49, 0x02}, "DWARFS\x02\x05z", std::nullopt);

  bool json_mode = false;
  EXPECT(run_cli({"sync"}, paths, json_mode).has_value());

  // Pin zeta as favorite + enable autostart + custom wrapper + env vars
  EXPECT(run_cli({"config", "zeta", "--favorite", "true", "--autostart", "true",
                  "--wrapper", "/usr/bin/env", "--env", "A=1", "--env", "B=2"},
                 paths, json_mode).has_value());

  auto db = Database::open(paths.db_path());
  EXPECT(db.has_value());
  auto list = db->list_apps(false);
  EXPECT(list.has_value() && list->size() == 2);
  EXPECT((*list)[0].id == "zeta" && (*list)[0].favorite); // favorite sorted first!

  auto as_file = paths.autostart_file_for("zeta");
  EXPECT(as_file.has_value() && fs::is_regular_file(*as_file));

  // Set custom sanitized PNG icon on zeta
  fs::path raw_icon = tmp.path / "custom.png";
  auto png = make_minimal_png(64, 64, true);
  {
    std::ofstream of(raw_icon, std::ios::binary);
    of.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
  }
  EXPECT(run_cli({"set-icon", "zeta", raw_icon.string()}, paths, json_mode).has_value());
  auto zeta_after = db->get_app("zeta")->value();
  EXPECT(zeta_after.icon_path.has_value() && fs::is_regular_file(*zeta_after.icon_path));

  // Create a backup file and verify cleanup-backups frees it
  auto bp = paths.backup_path_for("zeta");
  fs::copy_file(z_file, *bp);
  zeta_after.backup_path = bp->string();
  EXPECT(db->upsert_app(zeta_after).has_value());

  auto st_before = compute_storage_stats(paths, db->list_apps(true).value());
  EXPECT(st_before.backups_count == 1 && st_before.backups_total_bytes > 0);
  auto clean = cleanup_backups(paths, *db);
  EXPECT(clean.has_value() && clean->removed_count == 1 && clean->freed_bytes > 0);
  EXPECT(!fs::exists(*bp));
  EXPECT(!db->get_app("zeta")->value().backup_path.has_value());

  // Export library bundle -> clear config -> import bundle and verify full restore
  EXPECT(run_cli({"source", "zeta", "--kind", "github", "--repo", "example/zeta", "--tag-prefix", "v"},
                 paths, json_mode).has_value());
  fs::path bundle = tmp.path / "library.json";
  EXPECT(run_cli({"export", "--output", bundle.string()}, paths, json_mode).has_value());
  EXPECT(fs::is_regular_file(bundle));

  // Wipe zeta's favorite, env, autostart, and source, then re-import!
  EXPECT(run_cli({"config", "zeta", "--favorite", "false", "--autostart", "false", "--env-clear", "--wrapper", ""},
                 paths, json_mode).has_value());
  EXPECT(!fs::exists(*as_file));
  EXPECT(run_cli({"source", "zeta", "--clear"}, paths, json_mode).has_value());

  EXPECT(run_cli({"import", bundle.string(), "--include-launch"}, paths, json_mode).has_value());
  EXPECT(db->get_app("zeta")->value().favorite);
  EXPECT(db->get_update_source("zeta")->value().repo == "example/zeta");
  auto prof_restored = db->get_launch_profile("zeta").value();
  EXPECT(prof_restored.autostart && prof_restored.custom_wrapper == "/usr/bin/env");
  EXPECT(prof_restored.env["A"] == "1" && prof_restored.env["B"] == "2");
  EXPECT(fs::is_regular_file(*as_file));
}

TEST_CASE(v03_icon_scoring_desktop_actions_and_source_autodetect) {
  // Higher resolution PNG scores strictly higher than 32x32, and SVG beats raster
  auto p32 = sanitize_icon(make_minimal_png(32, 32, false));
  auto p256 = sanitize_icon(make_minimal_png(256, 256, false));
  EXPECT(p32.has_value() && p256.has_value());
  auto dim32 = png_dimensions(p32->bytes);
  auto dim256 = png_dimensions(p256->bytes);
  EXPECT(dim32.first == 32 && dim32.second == 32);
  EXPECT(dim256.first == 256 && dim256.second == 256);
  EXPECT(icon_quality_score(*p256) > icon_quality_score(*p32));

  std::string svg_raw = R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><rect width="64" height="64"/></svg>)SVG";
  auto s_svg = sanitize_icon(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t*>(svg_raw.data()), svg_raw.size()));
  EXPECT(s_svg.has_value());
  EXPECT(icon_quality_score(*s_svg) > icon_quality_score(*p256));

  // Desktop Actions extraction
  std::string desktop_src =
      "[Desktop Entry]\n"
      "Name=HeyListen Builder\n"
      "Exec=heylisten %U\n"
      "Homepage=https://github.com/heylisten/builder\n"
      "Actions=Play;Debug;\n"
      "\n"
      "[Desktop Action Play]\n"
      "Name=Play Preview\n"
      "Exec=heylisten --play --fullscreen\n"
      "\n"
      "[Desktop Action Debug]\n"
      "Name=Debug Console\n"
      "Exec=heylisten --debug\n";
  auto df = DesktopFile::parse(desktop_src);
  EXPECT(df.has_value());
  auto actions = df->list_actions();
  EXPECT(actions.size() == 2);
  EXPECT(actions[0].id == "Play" && actions[0].name == "Play Preview");
  EXPECT(actions[0].extra_args == "--play --fullscreen");
  EXPECT(actions[1].id == "Debug" && actions[1].name == "Debug Console");

  // Auto-detect source from Homepage
  auto src_hp = detect_suggested_source(*df, "heylisten.desktop", std::nullopt);
  EXPECT(src_hp.has_value() && src_hp->kind == "github" &&
         src_hp->repo == "heylisten/builder" && src_hp->origin == "desktop_homepage");

  // Auto-detect source from reverse-DNS desktop filename / StartupWMClass
  auto df_rdns = DesktopFile::parse("[Desktop Entry]\nName=Goverlay\nStartupWMClass=io.github.benjamimgois.goverlay\n");
  EXPECT(df_rdns.has_value());
  auto src_rdns = detect_suggested_source(*df_rdns, "io.github.benjamimgois.goverlay.desktop", std::nullopt);
  EXPECT(src_rdns.has_value() && src_rdns->kind == "github" &&
         src_rdns->repo == "benjamimgois/goverlay" && src_rdns->origin == "reverse_dns");

  // Auto-detect from X-AppImage-UpdateInformation
  auto df_upd = DesktopFile::parse(
      "[Desktop Entry]\nName=App\nX-AppImage-UpdateInformation=gh-releases-zsync|acme|demo|latest|*x86_64.AppImage.zsync\n");
  EXPECT(df_upd.has_value());
  auto src_upd = detect_suggested_source(*df_upd, "app.desktop", std::nullopt);
  EXPECT(src_upd.has_value() && src_upd->kind == "github" &&
         src_upd->repo == "acme/demo" && src_upd->origin == "desktop_upd_info");
}

TEST_CASE(v03_doctor_repair_and_data_cleanup) {
  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  EXPECT(paths.ensure_dirs().has_value());
  fs::create_directories(paths.default_appimages_dir);

  fs::path app_file = paths.default_appimages_dir / "demoapp.AppImage";
  write_synthetic_elf64(app_file, {0x41, 0x49, 0x02}, "DWARFS\x02\x05v1", std::nullopt);

  bool json_mode = false;
  EXPECT(run_cli({"sync"}, paths, json_mode).has_value());
  EXPECT(run_cli({"config", "demoapp", "--autostart", "true"}, paths, json_mode).has_value());

  auto db = Database::open(paths.db_path());
  EXPECT(db.has_value());
  auto rec = db->get_app("demoapp")->value();

  // Break desktop file, autostart, symlink, and add orphan icon + orphan backup
  {
    std::ofstream bad_df(rec.desktop_path);
    bad_df << "[Desktop Entry]\nName=Corrupted\nExec=/wrong/path\n";
  }
  auto as_file = paths.autostart_file_for("demoapp");
  EXPECT(as_file.has_value());
  fs::remove(*as_file);
  fs::path orphan_icon = paths.icons_dir() / "ghost-orphan.png";
  fs::path orphan_bak = paths.backups_dir() / "ghost-orphan.AppImage.bak";
  { std::ofstream f(orphan_icon); f << "x"; }
  { std::ofstream f(orphan_bak); f << "x"; }

  auto dry = run_doctor(paths, *db, /*fix=*/false, /*refresh_icons=*/false);
  EXPECT(dry.has_value() && dry->issues.size() >= 4 && dry->fixed_count == 0);

  auto fixed = run_doctor(paths, *db, /*fix=*/true, /*refresh_icons=*/false);
  EXPECT(fixed.has_value() && fixed->fixed_count >= 4);
  EXPECT(!fs::exists(orphan_icon));
  EXPECT(!fs::exists(orphan_bak));
  EXPECT(fs::is_regular_file(*as_file));

  // Second pass is completely clean
  auto clean = run_doctor(paths, *db, /*fix=*/false, /*refresh_icons=*/false);
  EXPECT(clean.has_value() && clean->issues.empty());

  // App data discovery + --clean-data on remove
  fs::path sb_dir = paths.state_dir / "sandboxes" / "demoapp";
  fs::path cfg_dir = paths.config_dir.parent_path() / "demoapp";
  fs::create_directories(sb_dir);
  fs::create_directories(cfg_dir);
  { std::ofstream f(sb_dir / "state.txt"); f << "sandbox"; }
  { std::ofstream f(cfg_dir / "prefs.json"); f << "{}"; }

  auto found_dirs = discover_app_data_dirs(paths, rec);
  EXPECT(found_dirs.size() == 2);

  EXPECT(run_cli({"remove", "demoapp", "--trash", "--clean-data"}, paths, json_mode).has_value());
  EXPECT(!fs::exists(sb_dir));
  EXPECT(!fs::exists(cfg_dir));
  EXPECT(fs::is_directory(paths.trash_dir / "files/demoapp"));
}

TEST_CASE(v04_rename_hide_mtime_sync_and_pango_escape) {
  // Pango markup escaping for desktop notifications
  EXPECT(escape_pango_markup("App <b>&</b> <script>") == "App &lt;b&gt;&amp;&lt;/b&gt; &lt;script&gt;");

  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  EXPECT(paths.ensure_dirs().has_value());
  fs::create_directories(paths.default_appimages_dir);

  fs::path app_file = paths.default_appimages_dir / "MyCoolApp.AppImage";
  write_synthetic_elf64(app_file, {0x41, 0x49, 0x02}, "DWARFS\x02\x05v1-payload", std::nullopt);

  bool json_mode = false;
  EXPECT(run_cli({"sync"}, paths, json_mode).has_value());

  auto db = Database::open(paths.db_path());
  EXPECT(db.has_value());
  auto initial = db->get_app("mycoolapp");
  EXPECT(initial.has_value() && initial->has_value());
  EXPECT((*initial)->file_mtime > 0);
  std::string orig_sha = (*initial)->sha256.value_or("");

  // Rename persistently -> updates DB & .desktop
  EXPECT(run_cli({"rename", "mycoolapp", "Cool", "Custom", "Name"}, paths, json_mode).has_value());
  auto renamed = db->get_app("mycoolapp")->value();
  EXPECT(renamed.name == "Cool Custom Name" && renamed.custom_name == "Cool Custom Name");
  {
    std::ifstream din(renamed.desktop_path);
    std::string dtxt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
    EXPECT(dtxt.find("Name=Cool Custom Name") != std::string::npos);
  }

  // Hide from desktop launcher -> writes NoDisplay=true and hides from default list
  EXPECT(run_cli({"hide", "mycoolapp"}, paths, json_mode).has_value());
  EXPECT(db->get_app("mycoolapp")->value().hidden);
  EXPECT(db->list_apps(false)->empty());
  EXPECT(db->list_apps(true)->size() == 1);
  {
    std::ifstream din(renamed.desktop_path);
    std::string dtxt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
    EXPECT(dtxt.find("NoDisplay=true") != std::string::npos);
  }

  // Overwrite AppImage file on disk with different bytes/mtime -> sync detects & re-integrates while PRESERVING custom_name & hidden!
  write_synthetic_elf64(app_file, {0x41, 0x49, 0x02}, "DWARFS\x02\x05v2-longer-payload-data", std::nullopt);
  auto sync_rep = sync_library(paths, *db);
  EXPECT(sync_rep.has_value() && sync_rep->updated.size() == 1 && sync_rep->updated[0] == "mycoolapp");
  auto after_sync = db->get_app("mycoolapp")->value();
  EXPECT(after_sync.sha256.value_or("") != orig_sha);
  EXPECT(after_sync.name == "Cool Custom Name" && after_sync.custom_name == "Cool Custom Name");
  EXPECT(after_sync.hidden);

  // Unhide & reset custom name
  EXPECT(run_cli({"unhide", "mycoolapp"}, paths, json_mode).has_value());
  EXPECT(!db->get_app("mycoolapp")->value().hidden);
  {
    std::ifstream din(after_sync.desktop_path);
    std::string dtxt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
    EXPECT(dtxt.find("NoDisplay=true") == std::string::npos);
  }
  EXPECT(run_cli({"rename", "mycoolapp", "--reset"}, paths, json_mode).has_value());
  auto reset = db->get_app("mycoolapp")->value();
  EXPECT(!reset.custom_name.has_value() && reset.name == "MyCoolApp");
}

TEST_CASE(static_metadata) {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  EXPECT(fd >= 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  EXPECT(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
  EXPECT(::listen(fd, 4) == 0);
  socklen_t size = sizeof(addr);
  EXPECT(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &size) == 0);
  const std::string base = "http://127.0.0.1:" + std::to_string(ntohs(addr.sin_port));
  auto server = std::async(std::launch::async, [fd]() {
    std::vector<std::string> requests;
    for (int i = 0; i < 7; ++i) {
      pollfd ready{fd, POLLIN, 0};
      if (::poll(&ready, 1, 3000) <= 0) break;
      int client = ::accept(fd, nullptr, nullptr);
      if (client < 0) break;
      std::string req;
      char buf[1024];
      while (req.find("\r\n\r\n") == std::string::npos) {
        auto n = ::read(client, buf, sizeof(buf));
        if (n <= 0) break;
        req.append(buf, static_cast<size_t>(n));
      }
      requests.push_back(req);
      std::string reply = "HTTP/1.1 ";
      if (req.starts_with("HEAD /redirect")) reply += "302 Found\r\nLocation: /asset\r\n";
      else if (req.starts_with("HEAD /partial")) reply += "405 Method Not Allowed\r\n";
      else if (req.find("If-None-Match:") != req.npos) reply += "304 Not Modified\r\n";
      else {
        reply += "200 OK\r\nContent-Length: 8192\r\n";
        if (req.starts_with("HEAD /asset")) reply += "ETag: \"v2\"\r\n";
        if (req.starts_with("GET /partial")) reply += "Last-Modified: Wed, 21 Oct 2015 07:28:00 GMT\r\n";
      }
      reply += "Connection: close\r\n\r\n";
      if (req.starts_with("GET ")) reply.append(8192, 'x'); // Server ignores Range.
      (void)::send(client, reply.data(), reply.size(), MSG_NOSIGNAL);
      ::close(client);
    }
    ::close(fd);
    return requests;
  });
  HttpClient client(true);
  auto metadata = [&](std::string path, std::optional<std::string_view> tag = {}) {
    return client.get_bytes(base + path, tag, {}, {}, 0, true).value();
  };
  auto asset = metadata("/redirect");
  EXPECT(asset.etag == "\"v2\"" && asset.body.empty());
  EXPECT(metadata("/asset", *asset.etag).not_modified);
  auto partial = metadata("/partial");
  EXPECT(partial.body.empty() && partial.last_modified.has_value());
  auto absent = metadata("/absent");
  EXPECT(!absent.etag && !absent.last_modified && absent.body.empty());
  auto requests = server.get();
  EXPECT(requests.size() == 7);
  EXPECT(requests[4].find("Range: bytes=0-0") != std::string::npos);
}

TEST_CASE(concurrent_initialization_and_versions) {
  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  std::vector<std::future<bool>> callers;
  for (int i = 0; i < 12; ++i) {
    callers.push_back(std::async(std::launch::async, [&paths] {
      auto db = Database::open(paths.db_path());
      return db && db->get_settings(paths) && db->list_apps(true);
    }));
  }
  for (auto& caller : callers) EXPECT(caller.get());
  EXPECT(compare_versions("2.1", "2.0") == VersionChange::Older);
  EXPECT(compare_versions("v1.02", "1.2.0") == VersionChange::Same);
  EXPECT(compare_versions("1.9", "release-v1.10", "release-") == VersionChange::Newer);
  EXPECT(compare_versions("nightly-a", "nightly-b") == VersionChange::Different);
  EXPECT(compare_versions("", "1.0") == VersionChange::Different);
}

TEST_CASE(recovery_and_conflicts) {
  TempDir tmp;
  Paths p = Paths::in_dir(tmp.path);
  auto db = Database::open(p.db_path()).value();
  p.ensure_dirs().value();
  fs::create_directories(p.default_appimages_dir);
  auto file = p.default_appimages_dir / "demo.AppImage";
  write_synthetic_elf64(file, {65,73,2}, "DWARFS01", std::nullopt);
  auto external = p.applications_dir / "demo.desktop";
  std::ofstream(external) << "external";
  auto a = integrate_appimage(p, db, file, {}).value();
  EXPECT(fs::file_size(external) == 8 && a.desktop_path != external);
  EXPECT(!integrate_appimage(p, db, file, {.id_override="second"}));
  auto other = tmp.path / "demo.AppImage";
  fs::copy_file(file, other);
  EXPECT(!integrate_appimage(p, db, other, {}));
  EXPECT(fs::exists(other));
  auto backup = p.backup_path_for(a.id).value();
  fs::copy_file(file, backup);
  a.backup_path = backup;
  a.backup_sha256 = a.sha256;
  a.backup_version = "1.0";
  a.icon_path = p.icons_dir() / "demo.svg";
  std::ofstream(*a.icon_path) << "icon";
  db.upsert_app(a).value();
  UpdateSource src{.app_id=a.id, .repo="old/demo", .etag="abc", .available_version="2.0",
                   .available_url="https://old.invalid/demo", .available_digest="sha256:abcd",
                   .notified_version="2.0"};
  db.upsert_update_source(src).value();
  auto counts = db.library_counts().value();
  EXPECT(counts.total == 1 && counts.hidden == 0 && counts.updates == 1);
  a.hidden = true;
  db.upsert_app(a).value();
  counts = db.library_counts().value();
  EXPECT(counts.total == 1 && counts.hidden == 1 && counts.updates == 0);
  a.hidden = false;
  db.upsert_app(a).value();
  bool json = false;
  run_cli({"source","demo","--repo","new/demo"},p,json).value();
  auto changed = db.get_update_source("demo").value().value();
  EXPECT(!changed.available_url && !changed.available_digest && !changed.available_version &&
         !changed.notified_version && !changed.etag);
  db.upsert_update_source(src).value();
  {
    auto lock = AppLock::acquire(p, a.id).value();
    EXPECT(!cleanup_backups(p, db));
    EXPECT(!run_doctor(p, db, true));
    EXPECT(!integrate_appimage(p, db, file, {}));
    EXPECT(fs::exists(backup));
  }
  fs::remove(file);
  run_doctor(p, db, true).value();
  EXPECT(fs::exists(backup) && fs::exists(*a.icon_path));
  rollback_app(p, db, a.id).value();
  EXPECT(fs::exists(file) && !db.get_update_source(a.id)->value().etag);
  std::ofstream(file) << "incomplete";
  auto result = sync_library(p, db).value();
  EXPECT(result.updated.empty() && !result.errors.empty());
  EXPECT(db.get_app(a.id)->value().sha256 == a.sha256);
}

TEST_CASE(selective_cleanup_and_autostart_ownership) {
  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  auto db = Database::open(paths.db_path()).value();
  auto file = tmp.path / "sample.AppImage";
  write_synthetic_elf64(file, {65,73,2}, "DWARFS01", std::nullopt);
  auto app = integrate_appimage(paths, db, file, {}).value();
  auto autostart = paths.autostart_file_for(app.id).value();
  fs::create_directories(autostart.parent_path());
  std::ofstream(autostart) << "external";
  bool json = false;
  EXPECT(!run_cli({"config",app.id,"--autostart","true"}, paths, json));
  EXPECT(!db.get_launch_profile(app.id)->autostart);
  auto sandbox = paths.state_dir / "sandboxes" / app.id;
  auto cfg = paths.config_dir.parent_path() / app.id;
  fs::create_directories(sandbox);
  fs::create_directories(cfg);
  EXPECT(!run_cli({"remove",app.id,"--trash","--data-dir",tmp.path.string()},paths,json));
  EXPECT(fs::exists(app.file_path) && fs::exists(cfg));
  run_cli({"remove",app.id,"--trash","--data-dir",cfg.string()},paths,json).value();
  EXPECT(fs::exists(sandbox) && !fs::exists(cfg) && !fs::exists(app.file_path));
  EXPECT(fs::file_size(autostart) == 8);
  EXPECT(fs::is_directory(paths.trash_dir / "files" / app.id));
}

TEST_CASE(profile_import_and_actions) {
  TempDir tmp;
  Paths p = Paths::in_dir(tmp.path);
  auto db = Database::open(p.db_path()).value();
  auto file = tmp.path / "sample.AppImage";
  write_synthetic_elf64(file, {65,73,2}, "DWARFS01", std::nullopt);
  auto a = integrate_appimage(p, db, file, {}).value();
  bool json = false;
  EXPECT(!run_cli({"config","sample","--sandbox","true","--wrapper","/usr/bin/env"},p,json));
  EXPECT(!a.symlink_path.has_value());
  auto bundle = (tmp.path / "bundle.json").string();
  run_cli({"export","--output",bundle},p,json).value();
  EXPECT((fs::status(bundle).permissions() & fs::perms::others_read) == fs::perms::none);
  run_cli({"rename","sample","changed"},p,json).value();
  run_cli({"source","sample","--repo","example/demo"},p,json).value();
  run_cli({"preview-import",bundle},p,json).value();
  EXPECT(!run_cli({"import",bundle,"--expect-sha256","wrong"},p,json));
  run_cli({"import",bundle,"--merge"},p,json).value();
  EXPECT(db.get_app(a.id)->value().custom_name == "changed" && db.get_update_source(a.id).value());
  run_cli({"import",bundle},p,json).value();
  EXPECT(!db.get_app(a.id)->value().custom_name && !db.get_update_source(a.id).value());
  std::ofstream(bundle) << R"({"apps":[{"id":"sample","launch_profile":{"custom_wrapper":"/usr/bin/env","autostart":true,"env":{"FOO":"visible-val","BAD=KEY":"drop"}},"update_source":{"kind":"github","repo":"a/b","allow_unverified":true}}]})";
  {
    std::ostringstream cap;
    auto* old_buf = std::cout.rdbuf(cap.rdbuf());
    bool j = false;
    auto prev_ok = run_cli({"--json", "preview-import", bundle}, p, j);
    std::cout.rdbuf(old_buf);
    EXPECT(prev_ok.has_value());
    auto env_json = Json::parse(cap.str());
    EXPECT(env_json.has_value());
    const Json* apps = env_json->find("data") ? env_json->find("data")->find("apps") : nullptr;
    EXPECT(apps && apps->is_array() && apps->as_array().size() == 1);
    const Json* prof = apps->as_array()[0].find("profile");
    EXPECT(prof && prof->is_object());
    const Json* env = prof->find("env");
    EXPECT(env && env->is_object());
    EXPECT(env->get_string("FOO") == "visible-val");
    EXPECT(env->find("BAD=KEY") == nullptr);
  }
  run_cli({"import",bundle},p,json).value();
  EXPECT(db.get_launch_profile(a.id)->custom_wrapper.empty());
  EXPECT(db.get_launch_profile(a.id)->env.empty());
  EXPECT(!fs::exists(*p.autostart_file_for(a.id)));
  EXPECT(!db.get_update_source(a.id)->value().allow_unverified);
  run_cli({"import",bundle,"--include-launch"},p,json).value();
  EXPECT(db.get_launch_profile(a.id)->env.at("FOO") == "visible-val");
  EXPECT(db.get_launch_profile(a.id)->env.count("BAD=KEY") == 0);
  auto df = DesktopFile::parse("[Desktop Entry]\nName=A\nX-AppImage-Version=1.0\n[Desktop Action Edit]\nExec=AppRun --edit \"two words\"\n").value();
  ExtractedAppImage image{.desktop=df};
  EXPECT(image.to_preview(file).version == "1.0");
  df.rewrite_for_capsule("/bin/capsule","demo",file,std::nullopt,std::nullopt);
  auto words = split_shell_words(df.list_actions()[0].extra_args);
  EXPECT(words.size()==2 && words[1]=="two words");
}

TEST_CASE(security_hardening_and_batch_queries) {
  // Desktop Exec quoting must escape literal '%' as '%%'
  EXPECT(quote_exec_arg("100%safe") == "\"100%%safe\"");

  // SquashFS reader must reject crafted header with uint64 offset overflow without crashing
  {
    TempDir tmp;
    fs::path bad_sq = tmp.path / "bad.sqfs";
    std::vector<uint8_t> hdr(128, 0);
    // magic 'hsqs'
    hdr[0] = 'h'; hdr[1] = 's'; hdr[2] = 'q'; hdr[3] = 's';
    uint32_t inodes = 1, bsize = 131072;
    uint16_t comp = 1, blog = 17, ver_maj = 4, ver_min = 0;
    uint64_t bytes_used = 128;
    uint64_t huge = UINT64_MAX - 8;
    std::memcpy(hdr.data() + 4, &inodes, 4);
    std::memcpy(hdr.data() + 12, &bsize, 4);
    std::memcpy(hdr.data() + 20, &comp, 2);
    std::memcpy(hdr.data() + 22, &blog, 2);
    std::memcpy(hdr.data() + 28, &ver_maj, 2);
    std::memcpy(hdr.data() + 30, &ver_min, 2);
    std::memcpy(hdr.data() + 40, &bytes_used, 8);
    std::memcpy(hdr.data() + 64, &huge, 8); // inode_table_start near UINT64_MAX
    std::ofstream f(bad_sq, std::ios::binary);
    f.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
    f.close();
    auto reader = SquashfsReader::open(bad_sq, 16);
    EXPECT(!reader.has_value());
  }

  // CLI source/import validation rejects non-https URLs and path-traversal repo slugs,
  // and batch DB loaders match per-app queries
  {
    TempDir tmp;
    Paths p = Paths::in_dir(tmp.path);
    auto db = Database::open(p.db_path()).value();
    p.ensure_dirs().value();
    fs::create_directories(p.default_appimages_dir);
    auto file = p.default_appimages_dir / "demo.AppImage";
    write_synthetic_elf64(file, {65, 73, 2}, "DWARFS01", std::nullopt);
    auto a = integrate_appimage(p, db, file, {}).value();
    bool json = false;
    EXPECT(!run_cli({"source", "demo", "--repo", "../escape"}, p, json).has_value());
    EXPECT(!run_cli({"source", "demo", "--kind", "static", "--url", "http://example.com/a.AppImage"}, p, json).has_value());
    EXPECT(run_cli({"source", "demo", "--repo", "owner/demo"}, p, json).has_value());
    EXPECT(run_cli({"config", "demo", "--gamemode", "true"}, p, json).has_value());

    auto all_src = db.get_all_update_sources().value();
    auto all_prof = db.get_all_launch_profiles().value();
    EXPECT(all_src.size() == 1 && all_src.at("demo").repo == "owner/demo");
    EXPECT(all_prof.size() == 1 && all_prof.at("demo").gamemode);

    // Import bundle with invalid http:// source URL or bad repo slug must record error, not store it
    auto bad_bundle = tmp.path / "bad_bundle.json";
    std::ofstream(bad_bundle) << R"({"apps":[{"id":"demo","update_source":{"kind":"static","url":"http://insecure.example/a.AppImage"}}]})";
    EXPECT(run_cli({"import", bad_bundle.string()}, p, json).has_value());
    EXPECT(db.get_update_source("demo")->value().kind == "github");

    // Multi-file backup cleanup (including rotated .prev.AppImage.next) clears all files and metadata
    auto b1 = p.backups_dir() / "demo.prev.AppImage";
    auto b2 = p.backups_dir() / "demo.prev.AppImage.next";
    std::ofstream(b1) << "old1";
    std::ofstream(b2) << "old2";
    a.backup_path = b2.string();
    db.upsert_app(a).value();
    auto cleaned = cleanup_backups(p, db);
    EXPECT(cleaned.has_value() && cleaned->removed_count == 2 && cleaned->freed_bytes == 8);
    EXPECT(!fs::exists(b1) && !fs::exists(b2));
    EXPECT(!db.get_app("demo")->value().backup_path.has_value());

    // `status --brief` must expose `last_checked_at` so Service.qml preserves the 6h cadence across restarts
    auto src_rec = db.get_update_source("demo")->value();
    src_rec.last_checked_at = "2026-12-16T01:00:00Z";
    db.upsert_update_source(src_rec).value();
    std::ostringstream cap_out;
    auto* old_buf = std::cout.rdbuf(cap_out.rdbuf());
    bool status_json = false;
    auto st_res = run_cli({"--json", "status", "--brief"}, p, status_json);
    std::cout.rdbuf(old_buf);
    EXPECT(st_res.has_value() && status_json);
    auto st_parsed = Json::parse(cap_out.str());
    EXPECT(st_parsed.has_value() && (*st_parsed)["data"]["last_checked_at"].as_string() == "2026-12-16T01:00:00Z");

    // Cross-origin CDN or signed redirects must not corrupt relative URLs inside .zsync files
    const std::string gh_zsync = "https://github.com/owner/app/releases/download/2.1/app-2.1.AppImage.zsync";
    const std::string cdn_zsync = "https://release-assets.githubusercontent.com/github-production-release-asset/123/uuid?sp=r&sig=abc";
    EXPECT(zsync_base_url(gh_zsync, cdn_zsync) == gh_zsync);
    EXPECT(zsync_base_url("https://dl.example.com/v2/app.zsync", "https://dl.example.com/blob/uuid?sig=1") ==
           "https://dl.example.com/v2/app.zsync");
    EXPECT(zsync_base_url("https://dl.example.com/latest/app.zsync", "https://dl.example.com/v2/app.zsync") ==
           "https://dl.example.com/v2/app.zsync");

    // Tilde expansion works in preview, integrate, and set-icon; invalid --env keys are rejected
    fs::path tilde_file = p.home_dir / "Downloads" / "tilde.AppImage";
    fs::create_directories(tilde_file.parent_path());
    write_synthetic_elf64(tilde_file, {65, 73, 2}, "DWARFS01", std::nullopt);
    EXPECT(run_cli({"preview", "~/Downloads/tilde.AppImage"}, p, json).has_value());
    EXPECT(run_cli({"integrate", "~/Downloads/tilde.AppImage", "--in-place"}, p, json).has_value());
    fs::path tilde_icon = p.home_dir / "Downloads" / "tilde.png";
    auto png = make_minimal_png(64, 64, false);
    {
      std::ofstream pf(tilde_icon, std::ios::binary);
      pf.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    }
    EXPECT(run_cli({"set-icon", "tilde", "~/Downloads/tilde.png"}, p, json).has_value());
    EXPECT(!run_cli({"config", "tilde", "--env", "BAD-KEY=1"}, p, json).has_value());
    EXPECT(run_cli({"config", "tilde", "--env", "GOOD_KEY=1"}, p, json).has_value());

    // Crafted ELF64 with e_shoff near UINT64_MAX must not wrap around in read_upd_info_section
    fs::path wrap_elf = tmp.path / "wrap.AppImage";
    std::vector<uint8_t> elf(128, 0);
    elf[0] = 0x7F; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 2; elf[5] = 1; elf[6] = 1; elf[8] = 'A'; elf[9] = 'I'; elf[10] = 2;
    uint16_t em = 62, shentsize = 64, shnum = 2, shstrndx = 1;
    uint64_t shoff = UINT64_MAX - 10;
    std::memcpy(elf.data() + 18, &em, 2);
    std::memcpy(elf.data() + 40, &shoff, 8);
    std::memcpy(elf.data() + 58, &shentsize, 2);
    std::memcpy(elf.data() + 60, &shnum, 2);
    std::memcpy(elf.data() + 62, &shstrndx, 2);
    {
      std::ofstream ef(wrap_elf, std::ios::binary);
      ef.write(reinterpret_cast<const char*>(elf.data()), static_cast<std::streamsize>(elf.size()));
    }
    auto wrap_insp = inspect_appimage(wrap_elf);
    EXPECT(wrap_insp.has_value() && !wrap_insp->upd_info.has_value());

    // Desktop Action Exec with %U and literal %% must keep %U unquoted in .desktop and strip it for --action
    auto act_df = DesktopFile::parse(
        "[Desktop Entry]\nName=Browser\nExec=browser %U\n"
        "[Desktop Action incognito]\nName=Private\nExec=browser --incognito --fmt \"100%%ok\" %U\n").value();
    act_df.rewrite_for_capsule("/bin/capsule", "browser", file, std::nullopt, std::nullopt);
    std::string act_rendered = act_df.render();
    EXPECT(act_rendered.find("launch --new-instance browser -- --incognito --fmt \"100%%ok\" %U") != std::string::npos);
    auto act_list = act_df.list_actions();
    EXPECT(act_list.size() == 1);
    auto act_words = split_shell_words(act_list[0].extra_args);
    EXPECT(act_words.size() == 3 && act_words[0] == "--incognito" &&
           act_words[1] == "--fmt" && act_words[2] == "100%ok");

    // Out-of-range JSON doubles and large/invalid intervals must not UB or wrap
    auto big_num = Json::parse(R"({"big":1e30,"wrap":4294967296})").value();
    EXPECT(big_num.get_int("big").value_or(-1) == 0);
    EXPECT(big_num.get_int("wrap").value_or(-1) == 4294967296LL);
    fs::path wrap_bundle = tmp.path / "wrap_interval.json";
    std::ofstream(wrap_bundle) << R"({"settings":{"check_interval_minutes":4294967296},"apps":[]})";
    EXPECT(run_cli({"import", wrap_bundle.string()}, p, json).has_value());
    EXPECT(db.get_settings(p)->check_interval_minutes == 10080u);
    EXPECT(!run_cli({"settings", "--interval", "-5"}, p, json).has_value());
    EXPECT(!run_cli({"settings", "--interval", "12abc"}, p, json).has_value());
    EXPECT(run_cli({"settings", "--interval", "360"}, p, json).has_value());
  }
}

TEST_CASE(v054_autodetect_digest_and_url_inference) {
  auto yml_gh = parse_app_update_yml(
      "owner: hydralauncher\n"
      "repo: 'hydra' # comment\n"
      "provider: github\n"
      "updaterCacheDirName: hydralauncher-updater\n");
  EXPECT(yml_gh.has_value() && yml_gh->kind == "github" &&
         yml_gh->repo == "hydralauncher/hydra" && !yml_gh->allow_prereleases &&
         yml_gh->origin == "app_update_yml");

  auto yml_pre = parse_app_update_yml("provider: github\nowner: acme\nrepo: app\nreleaseType: prerelease\n");
  EXPECT(yml_pre.has_value() && yml_pre->allow_prereleases);

  EXPECT(!parse_app_update_yml("provider: generic\nurl: https://example.com/latest\n").has_value());
  EXPECT(!parse_app_update_yml("provider: github\nowner: ..\nrepo: evil\n").has_value());

  std::string ente_xml =
      R"XML(<component type="desktop-application">
        <id>enteauth</id>
        <url type="homepage">https://ente.com/auth</url>
        <url type="vcs-browser">https://github.com/ente/ente</url>
        <developer id="io.github.ente-io.ente"><name>Ente</name></developer>
      </component>)XML";
  auto as_ente = parse_appstream_source(ente_xml);
  EXPECT(as_ente.has_value() && as_ente->kind == "github" &&
         as_ente->repo == "ente/ente" && as_ente->origin == "appstream");

  std::string gl_xml =
      R"XML(<component><url type="bugtracker">https://gitlab.com/group/sub/proj/-/issues</url></component>)XML";
  auto as_gl = parse_appstream_source(gl_xml);
  EXPECT(as_gl.has_value() && as_gl->kind == "gitlab" && as_gl->repo == "group/sub/proj");

  std::string rdns_xml =
      R"XML(<component><developer id="io.github.acme.demo"><name>Acme</name></developer></component>)XML";
  auto as_rdns = parse_appstream_source(rdns_xml);
  EXPECT(as_rdns.has_value() && as_rdns->kind == "github" && as_rdns->repo == "acme/demo");

  auto df_empty = DesktopFile::parse("[Desktop Entry]\nName=Demo\n").value();
  auto upd_pre = parse_upd_info("gh-releases-zsync|acme|demo|latest-pre|demo-*x86_64.AppImage.ZSYNC");
  EXPECT(upd_pre.has_value());
  auto ss_pre = detect_suggested_source(df_empty, "demo.desktop", upd_pre);
  EXPECT(ss_pre.has_value() && ss_pre->allow_prereleases &&
         ss_pre->filename_glob == "demo-*x86_64.AppImage" && !ss_pre->tag_prefix.has_value());

  auto upd_cont = parse_upd_info("gh-releases-zsync|acme|demo|continuous|*x86_64.AppImage.zsync");
  auto ss_cont = detect_suggested_source(df_empty, "demo.desktop", upd_cont);
  EXPECT(ss_cont.has_value() && ss_cont->allow_prereleases && ss_cont->tag_prefix == "continuous");

  auto inf_gh = infer_source_from_download_url(
      "https://github.com/owner/repo/releases/download/v1.2.3/App-1.2.3-x86_64.AppImage", true);
  EXPECT(inf_gh.has_value() && inf_gh->kind == "github" &&
         inf_gh->repo == "owner/repo" && !inf_gh->allow_unverified);

  auto inf_cb = infer_source_from_download_url(
      "https://codeberg.org/owner/repo/releases/download/v1.0/app.AppImage", true);
  EXPECT(inf_cb.has_value() && inf_cb->kind == "codeberg" && inf_cb->repo == "owner/repo");

  auto inf_gl = infer_source_from_download_url(
      "https://gitlab.com/group/sub/app/-/releases/v2.0/downloads/app.AppImage", true);
  EXPECT(inf_gl.has_value() && inf_gl->kind == "gitlab" && inf_gl->repo == "group/sub/app");

  auto inf_zs = infer_source_from_download_url("https://dl.example.com/app.AppImage.zsync", false);
  EXPECT(inf_zs.has_value() && inf_zs->kind == "zsync" && !inf_zs->allow_unverified);

  auto inf_st = infer_source_from_download_url("https://releases.example.com/App-latest.AppImage", true);
  EXPECT(inf_st.has_value() && inf_st->kind == "static" && inf_st->allow_unverified);
  EXPECT(!infer_source_from_download_url("https://releases.example.com/App-latest.AppImage", false).has_value());
  EXPECT(!infer_source_from_download_url("http://releases.example.com/App.AppImage", true).has_value());
  EXPECT(!infer_source_from_download_url("https://user:pass@releases.example.com/App.AppImage", true).has_value());

  const std::string sha_a(64, 'a');
  const std::string sha_b(64, 'b');
  auto same_sha = evaluate_update_status(std::nullopt, sha_a, "v1.0.0", "sha256:" + sha_a);
  EXPECT(!same_sha.available && !same_sha.version_differs);

  auto rolling = evaluate_update_status("nightly", sha_a, "nightly", "sha256:" + sha_b);
  EXPECT(rolling.available && !rolling.version_differs);

  auto same_num = evaluate_update_status("1.5.5", sha_a, "1.5.5", "sha256:" + sha_b);
  EXPECT(!same_num.available);

  TempDir tmp;
  Paths p = Paths::in_dir(tmp.path);
  auto db = Database::open(p.db_path()).value();
  p.ensure_dirs().value();
  fs::create_directories(p.default_appimages_dir);
  auto file = p.default_appimages_dir / "preapp.AppImage";
  write_synthetic_elf64(file, {65, 73, 2}, "DWARFS01",
                        "gh-releases-zsync|acme|preapp|latest-pre|*x86_64.AppImage.zsync");
  auto app = integrate_appimage(p, db, file, {}).value();
  auto auto_src = db.get_update_source(app.id).value();
  EXPECT(auto_src.has_value() && auto_src->kind == "github" &&
         auto_src->repo == "acme/preapp" && auto_src->allow_prereleases);

  bool json = false;
  EXPECT(run_cli({"source", app.id, "--clear"}, p, json).has_value());
  EXPECT(!db.get_update_source(app.id).value().has_value());
  EXPECT(run_cli({"source", app.id, "--detect"}, p, json).has_value());
  auto redetected = db.get_update_source(app.id).value();
  EXPECT(redetected.has_value() && redetected->repo == "acme/preapp" && redetected->allow_prereleases);

  UpdateSource digest_src = *redetected;
  digest_src.available_version = "v9.9.9";
  digest_src.available_digest = "sha256:" + app.sha256.value();
  db.upsert_update_source(digest_src).value();
  EXPECT(db.library_counts().value().updates == 0);
  EXPECT(!db.build_app_view(app, {}).value().update_available);

  auto plain_file = p.default_appimages_dir / "plain.AppImage";
  write_synthetic_elf64(plain_file, {65, 73, 2}, "DWARFS01", std::nullopt);
  auto plain_app = integrate_appimage(p, db, plain_file, {}).value();
  EXPECT(!run_cli({"source", plain_app.id, "--detect"}, p, json).has_value());
}

TEST_CASE(v060_tokens_electron_yml_catalog_pin_sandbox_and_side_by_side) {
  std::string yml =
      "version: 26.12.1\n"
      "files:\n"
      "  - url: Trezor-Suite-26.12.1-linux-arm64.AppImage\n"
      "    sha512: AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\n"
      "    size: 100\n"
      "  - url: Trezor-Suite-26.12.1-linux-x86_64.AppImage\n"
      "    sha512: J5q4R7kc8+hGB0jfyCsngUUb8M194TYNuq6pd/MsiBQVG3fbK/NdeLpjwp/8xvywGwrmNDHE2Ff1HYX8m0RbDQ==\n"
      "    size: 177152153\n"
      "releaseNotes: |\n"
      "  - Added dark mode\n"
      "  - Fixed crashes\n";
  auto parsed_yml = parse_electron_latest_yml(
      yml, "https://data.trezor.io/suite/releases/desktop/latest/latest-linux.yml",
      std::nullopt, AppImageArch::X86_64);
  EXPECT(parsed_yml.has_value());
  EXPECT(parsed_yml->version == "26.12.1");
  EXPECT(parsed_yml->asset_name == "Trezor-Suite-26.12.1-linux-x86_64.AppImage");
  EXPECT(parsed_yml->download_url == "https://data.trezor.io/suite/releases/desktop/latest/Trezor-Suite-26.12.1-linux-x86_64.AppImage");
  EXPECT(parsed_yml->size == 177152153ULL);
  EXPECT(parsed_yml->sha512_hex.has_value() && parsed_yml->sha512_hex->size() == 128);
  EXPECT(parsed_yml->release_notes.has_value() && parsed_yml->release_notes->find("Added dark mode") != std::string::npos);
  EXPECT(!parse_electron_latest_yml("files: []\n", "https://example.com/latest-linux.yml", std::nullopt, AppImageArch::X86_64).has_value());

  TempDir tmp;
  Paths p = Paths::in_dir(tmp.path);
  EXPECT(p.ensure_dirs().has_value());
  fs::create_directories(p.default_appimages_dir);
  fs::create_directories(p.home_dir / "Downloads");
  fs::create_directories(p.home_dir / "Games");

  auto binds = parse_sandbox_extra_paths("~/Downloads:ro, ~/Games:rw, /:rw, /etc:ro", p.home_dir);
  EXPECT(binds.size() == 2 && !binds[0].read_write && binds[1].read_write);

  bool json = false;
  EXPECT(run_cli({"settings", "--github-token", "ghp_secret_test_token"}, p, json).has_value());
  EXPECT((fs::status(p.tokens_path()).permissions() & fs::perms::others_read) == fs::perms::none);
  EXPECT(load_stored_tokens(p).github == "ghp_secret_test_token");
  {
    std::ostringstream cap;
    auto* old_buf = std::cout.rdbuf(cap.rdbuf());
    bool j = false;
    auto ok = run_cli({"--json", "settings"}, p, j);
    std::cout.rdbuf(old_buf);
    EXPECT(ok.has_value());
    EXPECT(cap.str().find("ghp_secret_test_token") == std::string::npos);
    auto sj = Json::parse(cap.str()).value();
    EXPECT(sj["data"]["has_github_token"].as_bool() == true);
    EXPECT(sj["data"]["has_gitlab_token"].as_bool() == false);
  }
  EXPECT(run_cli({"settings", "--github-token", ""}, p, json).has_value());
  EXPECT(!fs::exists(p.tokens_path()));

  auto db = Database::open(p.db_path()).value();
  auto src1 = tmp.path / "Demo.AppImage";
  auto src2 = tmp.path / "Demo.AppImage";
  write_synthetic_elf64(src1, {65, 73, 2}, "DWARFS01v1", std::nullopt);
  auto app1 = integrate_appimage(p, db, src1, {.copy_instead_of_move = true}).value();
  EXPECT(app1.id == "demo");
  auto app2 = integrate_appimage(p, db, src2, {.copy_instead_of_move = true, .side_by_side = true}).value();
  EXPECT(app2.id == "demo-2" && app2.name == "Demo (2)" && app2.file_path != app1.file_path);

  EXPECT(run_cli({"source", "demo", "--kind", "electron-yml", "--url", "https://data.trezor.io/suite/releases/desktop/latest"}, p, json).has_value());
  auto us = db.get_update_source("demo").value().value();
  us.available_version = "2.0.0";
  us.available_notes = "Changelog item";
  us.available_page_url = "https://example.com/releases/2.0.0";
  db.upsert_update_source(us).value();
  EXPECT(db.library_counts().value().updates == 1);
  EXPECT(run_cli({"source", "demo", "--pin", "true"}, p, json).has_value());
  EXPECT(db.library_counts().value().updates == 0);
  EXPECT(!db.build_app_view(app1, {}).value().update_available);
  EXPECT(run_cli({"source", "demo", "--pin", "false"}, p, json).has_value());
  EXPECT(db.library_counts().value().updates == 1);

  EXPECT(!run_cli({"config", "demo", "--sandbox", "true", "--portable-home", "true"}, p, json).has_value());
  EXPECT(run_cli({"config", "demo", "--sandbox", "true", "--sandbox-net", "false",
                  "--sandbox-strict-dev", "true", "--sandbox-paths", "~/Downloads:ro",
                  "--wm-class", "MyCustomWM", "--autostart", "true", "--autostart-delay", "15"},
                 p, json).has_value());
  auto prof = db.get_launch_profile("demo").value();
  EXPECT(prof.sandbox && !prof.sandbox_net && prof.sandbox_strict_dev &&
         prof.sandbox_extra_paths == "~/Downloads:ro" &&
         prof.custom_wm_class == "MyCustomWM" && prof.autostart_delay == 15u);
  {
    std::ifstream din(app1.desktop_path);
    std::string dtxt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
    EXPECT(dtxt.find("StartupWMClass=MyCustomWM") != std::string::npos);
  }
  {
    std::ifstream ain(*p.autostart_file_for("demo"));
    std::string atxt((std::istreambuf_iterator<char>(ain)), std::istreambuf_iterator<char>());
    EXPECT(atxt.find("--delay 15") != std::string::npos);
    EXPECT(atxt.find("X-GNOME-Autostart-Delay=15") != std::string::npos);
  }
}

TEST_CASE(v070_hardened_bwrap_rolling_zsync_fts_stats_doctor_and_daemon) {
  TempDir tmp;
  Paths p = Paths::in_dir(tmp.path);
  EXPECT(p.ensure_dirs().has_value());
  fs::create_directories(p.default_appimages_dir);

  fs::path rtd = tmp.path / "runtime";
  fs::create_directories(rtd / "hypr");
  fs::create_directories(rtd / "pulse");
  fs::create_directories(rtd / "gnupg");
  fs::create_directories(rtd / "keyring");
  { std::ofstream f(rtd / "wayland-1"); }
  { std::ofstream f(rtd / "pipewire-0"); }
  { std::ofstream f(rtd / "pulse" / "native"); }
  { std::ofstream f(rtd / "bus"); }
  { std::ofstream f(rtd / "hypr" / "socket"); }
  fs::path proxy_sock = tmp.path / "dbus-proxy.sock";
  { std::ofstream f(proxy_sock); }

  std::map<std::string, std::string> host_env = {
      {"XDG_RUNTIME_DIR", rtd.string()},
      {"WAYLAND_DISPLAY", "wayland-1"},
      {"LANG", "en_US.UTF-8"},
      {"GH_TOKEN", "ghp_must_not_leak"},
      {"GITHUB_TOKEN", "ghp_must_not_leak_2"},
      {"HYPRLAND_INSTANCE_SIGNATURE", "secret_hypr_sig"},
      {"SSH_AUTH_SOCK", "/tmp/ssh-agent.sock"},
      {"DBUS_SESSION_BUS_ADDRESS", "unix:path=" + (rtd / "bus").string()},
  };
  BwrapLaunchOptions bopts{
      .bwrap_bin = "/usr/bin/bwrap",
      .app_path = tmp.path / "demo.AppImage",
      .sandbox_home = tmp.path / "sbhome",
      .host_home = p.home_dir,
      .allow_net = false,
      .strict_dev = true,
      .extra_env = {{"APP_CUSTOM", "yes"}},
      .wayland_hint = "wayland",
      .dbus_proxy_socket = proxy_sock,
      .host_env_override = &host_env,
  };
  auto argv = build_bwrap_argv(bopts);
  auto has_arg = [&](std::string_view a) {
    return std::find(argv.begin(), argv.end(), a) != argv.end();
  };
  auto has_pair = [&](std::string_view a, std::string_view b) {
    for (size_t i = 0; i + 1 < argv.size(); ++i) {
      if (argv[i] == a && argv[i + 1] == b) return true;
    }
    return false;
  };
  EXPECT(has_arg("--unshare-pid"));
  EXPECT(has_arg("--unshare-ipc"));
  EXPECT(has_arg("--unshare-uts"));
  EXPECT(has_arg("--unshare-cgroup-try"));
  EXPECT(has_arg("--new-session"));
  EXPECT(has_pair("--cap-drop", "ALL"));
  EXPECT(has_arg("--clearenv"));
  EXPECT(has_arg("--unshare-net"));
  EXPECT(has_pair("--tmpfs", rtd.string()));
  EXPECT(!has_pair("--bind", rtd.string()));
  EXPECT(has_pair("--bind", (rtd / "wayland-1").string()));
  EXPECT(has_pair("--bind", (rtd / "pipewire-0").string()));
  EXPECT(has_pair("--bind", proxy_sock.string()));
  EXPECT(!has_arg("GH_TOKEN"));
  EXPECT(!has_arg("ghp_must_not_leak"));
  EXPECT(!has_arg("GITHUB_TOKEN"));
  EXPECT(!has_arg("HYPRLAND_INSTANCE_SIGNATURE"));
  EXPECT(!has_arg("SSH_AUTH_SOCK"));
  EXPECT(has_pair("--setenv", "APP_CUSTOM"));
  EXPECT(has_pair("--setenv", "WAYLAND_DISPLAY"));
  EXPECT(has_pair("--setenv", "DBUS_SESSION_BUS_ADDRESS"));

  EXPECT(parse_generic_electron_yml_url("provider: generic\nurl: https://data.trezor.io/suite/releases/desktop/latest\n")
         == "https://data.trezor.io/suite/releases/desktop/latest");
  EXPECT(!parse_generic_electron_yml_url("provider: generic\nurl: http://insecure.example.com\n").has_value());
  EXPECT(check_free_disk_space(tmp.path, 1024).has_value());
  EXPECT(!check_free_disk_space(tmp.path, UINT64_MAX / 2).has_value());

  constexpr size_t kBs = 2048;
  std::vector<uint8_t> target_data(kBs * 4);
  for (size_t i = 0; i < target_data.size(); ++i) {
    target_data[i] = static_cast<uint8_t>((((i * 73) ^ ((i >> 8) * 31)) + 19) & 0xFF);
  }
  std::vector<uint8_t> shifted_seed(37, 0xEE);
  shifted_seed.insert(shifted_seed.end(), target_data.begin(), target_data.end());
  for (size_t i = 37 + kBs * 2; i < 37 + kBs * 3; ++i) shifted_seed[i] ^= 0x3Cu;

  int srv_fd = ::socket(AF_INET, SOCK_STREAM, 0);
  EXPECT(srv_fd >= 0);
  int opt = 1;
  ::setsockopt(srv_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  EXPECT(::bind(srv_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
  socklen_t alen = sizeof(addr);
  EXPECT(::getsockname(srv_fd, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
  uint16_t port = ntohs(addr.sin_port);
  EXPECT(::listen(srv_fd, 4) == 0);

  std::string target_sha1 = sha1_bytes(target_data);
  std::string base_url = "http://127.0.0.1:" + std::to_string(port) + "/";
  std::string hdr = "zsync: 0.6.2\nFilename: app.AppImage\nBlocksize: " + std::to_string(kBs) +
                    "\nLength: " + std::to_string(target_data.size()) +
                    "\nHash-Lengths: 1,2,8\nURL: " + base_url + "app.AppImage\nSHA-1: " + target_sha1 + "\n\n";
  std::vector<uint8_t> ctrl_raw(hdr.begin(), hdr.end());
  for (size_t blk = 0; blk < 4; ++blk) {
    std::span<const uint8_t> sp(target_data.data() + blk * kBs, kBs);
    uint32_t rs = zsync_rsum(sp, 2);
    ctrl_raw.push_back(static_cast<uint8_t>((rs >> 8) & 0xFF));
    ctrl_raw.push_back(static_cast<uint8_t>(rs & 0xFF));
    auto h = md4(sp);
    ctrl_raw.insert(ctrl_raw.end(), h.begin(), h.begin() + 8);
  }
  std::thread server([srv_fd, target_data]() {
    int cfd = ::accept(srv_fd, nullptr, nullptr);
    if (cfd >= 0) {
      std::string req;
      char buf[1024];
      while (req.find("\r\n\r\n") == std::string::npos) {
        ssize_t n = ::read(cfd, buf, sizeof(buf));
        if (n <= 0) break;
        req.append(buf, static_cast<size_t>(n));
      }
      size_t rpos = to_lower_ascii(req).find("range: bytes=");
      if (rpos != std::string::npos) {
        size_t eol = req.find("\r\n", rpos);
        std::string spec = req.substr(rpos + 13, eol - (rpos + 13));
        size_t dash = spec.find('-');
        size_t s = std::stoull(spec.substr(0, dash));
        size_t e = std::stoull(spec.substr(dash + 1));
        size_t len = e - s + 1;
        std::string resp = "HTTP/1.1 206 Partial Content\r\nContent-Length: " + std::to_string(len) +
                           "\r\nContent-Range: bytes " + std::to_string(s) + "-" + std::to_string(e) + "/" +
                           std::to_string(target_data.size()) + "\r\nConnection: close\r\n\r\n";
        (void)::write(cfd, resp.data(), resp.size());
        (void)::write(cfd, target_data.data() + s, len);
      }
      ::close(cfd);
    }
    ::close(srv_fd);
  });

  fs::path seed_path = tmp.path / "shifted_seed.AppImage";
  fs::path dest_path = tmp.path / "shifted_dest.AppImage";
  {
    std::ofstream sf(seed_path, std::ios::binary);
    sf.write(reinterpret_cast<const char*>(shifted_seed.data()), static_cast<std::streamsize>(shifted_seed.size()));
  }
  auto ctrl = parse_zsync(ctrl_raw, base_url + "app.AppImage.zsync");
  EXPECT(ctrl.has_value());
  HttpClient client(true);
  auto report = download_with_zsync(client, *ctrl, seed_path, dest_path, nullptr);
  server.join();
  EXPECT(report.has_value() && report->used_delta && report->reused_bytes == kBs * 3 && report->downloaded_bytes == kBs);

  auto db = Database::open(p.db_path()).value();

  fs::path a1 = p.default_appimages_dir / "Alpha.AppImage";
  fs::path a2 = p.default_appimages_dir / "Beta.AppImage";
  write_synthetic_elf64(a1, {65, 73, 2}, "DWARFS01a1", std::nullopt);
  write_synthetic_elf64(a2, {65, 73, 2}, "DWARFS01a2", std::nullopt);
  auto srep = sync_library(p, db).value();
  EXPECT(srep.added.size() == 2);
  EXPECT(db.record_launch("alpha").has_value());
  EXPECT(db.record_launch("alpha").has_value());
  auto loaded = db.get_app("alpha").value().value();
  EXPECT(loaded.launch_count == 2 && loaded.last_launched_at.has_value());

  { std::ofstream f(p.default_appimages_dir / ".capsule-dl-orphan"); f << "x"; }
  fs::create_directories(p.state_dir / "sandboxes" / "ghost-app");
  auto doc = run_doctor(p, db, true).value();
  EXPECT(!fs::exists(p.default_appimages_dir / ".capsule-dl-orphan"));
  EXPECT(!fs::exists(p.state_dir / "sandboxes" / "ghost-app"));
  EXPECT(doc.fixed_count >= 2);
}

TEST_CASE(v080_parser_hardening_verify_history_themes_and_completions) {
  {
    auto s1 = sanitize_svg("<svg/onload=alert(1)><rect x=\"0\"onload=evil()/></svg>");
    EXPECT(s1.has_value());
    std::string out1(reinterpret_cast<const char*>(s1->data()), s1->size());
    EXPECT(to_lower_ascii(out1).find("onload") == std::string::npos);

    EXPECT(!sanitize_svg("<svg><rect fill=\"&#106;avascript:alert(1)\"/></svg>").has_value());
    EXPECT(!sanitize_svg("<svg><style>a{background:u\\72 l(https://evil)}</style></svg>").has_value());

    auto s2 = sanitize_svg("<svg><scr<script></script>ipt>alert(1)</script><image href=https://evil/x.png/><feImage href=\"https://evil/y.png\"/><animate onbegin=\"x\"/><rect/></svg>");
    if (s2.has_value()) {
      std::string out2(reinterpret_cast<const char*>(s2->data()), s2->size());
      std::string low2 = to_lower_ascii(out2);
      EXPECT(low2.find("evil") == std::string::npos);
      EXPECT(low2.find("<feimage") == std::string::npos);
      EXPECT(low2.find("<animate") == std::string::npos);
      EXPECT(low2.find("<script") == std::string::npos);
    }

    auto s3 = sanitize_svg("<svg><image href=\"data:image/svg+xml;base64,PHN2Zz4=\"/></svg>");
    if (s3.has_value()) {
      std::string out3(reinterpret_cast<const char*>(s3->data()), s3->size());
      EXPECT(to_lower_ascii(out3).find("data:image/svg") == std::string::npos);
    }
  }

  {
    auto df = DesktopFile::parse(
        "[Desktop Entry]\nType=Application\nName=Evil\nExec=evil %U\nDBusActivatable=true\nHidden=true\n"
        "X-Capsule-Managed=true\nX-Capsule-AppId=other\n\n"
        "[Desktop Action new]\nName=New\nExec=evil --new\nPath=/tmp\nDBusActivatable=true\n").value();
    df.rewrite_for_capsule("/usr/bin/capsule", "demo", "/tmp/demo.AppImage", std::nullopt, std::nullopt);
    EXPECT(!df.get("DBusActivatable").has_value());
    EXPECT(!df.get("Hidden").has_value());
    EXPECT(df.get("X-Capsule-AppId") == "demo");
    std::string rendered = df.render();
    EXPECT(rendered.find("DBusActivatable") == std::string::npos);
    EXPECT(rendered.find("Path=") == std::string::npos);
  }

  {
    auto lone = Json::parse("\"\\uD800\"").value();
    EXPECT(lone.as_string() == "\xEF\xBF\xBD");
    auto lone_then_a = Json::parse("\"\\uD800\\u0041\"").value();
    EXPECT(lone_then_a.as_string() == "\xEF\xBF\xBD" "A");
    auto pair = Json::parse("\"\\uD83D\\uDE00\"").value();
    EXPECT(pair.as_string() == "\xF0\x9F\x98\x80");
    auto low_lone = Json::parse("\"\\uDC00\"").value();
    EXPECT(low_lone.as_string() == "\xEF\xBF\xBD");
  }

  TempDir tmp;
  Paths p = Paths::in_dir(tmp.path);
  EXPECT(p.ensure_dirs().has_value());
  fs::create_directories(p.default_appimages_dir);
  fs::create_directories(p.home_dir / ".local/share/fonts");
  fs::create_directories(p.home_dir / ".config/gtk-4.0");

  std::map<std::string, std::string> empty_env;
  BwrapLaunchOptions bopts{
      .bwrap_bin = "/usr/bin/bwrap",
      .app_path = tmp.path / "demo.AppImage",
      .sandbox_home = tmp.path / "sbhome",
      .host_home = p.home_dir,
      .host_env_override = &empty_env,
  };
  auto argv = build_bwrap_argv(bopts);
  auto has_ro = [&](const fs::path& d) {
    std::string s = fs::canonical(d).string();
    for (size_t i = 0; i + 2 < argv.size(); ++i) {
      if (argv[i] == "--ro-bind" && argv[i + 1] == s) return true;
    }
    return false;
  };
  EXPECT(has_ro(p.home_dir / ".local/share/fonts"));
  EXPECT(has_ro(p.home_dir / ".config/gtk-4.0"));

  auto db = Database::open(p.db_path()).value();
  fs::path src = tmp.path / "VerifyMe.AppImage";
  write_synthetic_elf64(src, {65, 73, 2}, "DWARFS01verify", std::nullopt);
  auto app = integrate_appimage(p, db, src, {.copy_instead_of_move = true}).value();

  auto v1 = verify_installed_apps(db, app.id).value();
  EXPECT(v1.size() == 1 && v1[0].status == "ok");
  {
    std::ofstream append(app.file_path, std::ios::binary | std::ios::app);
    append << "X";
  }
  auto v2 = verify_installed_apps(db, app.id).value();
  EXPECT(v2.size() == 1 && v2[0].status == "mismatch");

  for (const char* removed_cmd : {"completions", "daemon", "extract", "history", "register-mime"}) {
    bool j = false;
    EXPECT(!run_cli({removed_cmd}, p, j).has_value());
  }
}

TEST_CASE(v090_sandbox_dns_proc_tracking_stdin_tokens_sig_and_hardening) {
  TempDir tmp;
  Paths p = Paths::in_dir(tmp.path);
  EXPECT(p.ensure_dirs().has_value());
  fs::create_directories(p.default_appimages_dir);

  EXPECT((fs::status(p.state_dir).permissions() & fs::perms::group_all) == fs::perms::none);
  EXPECT((fs::status(p.state_dir).permissions() & fs::perms::others_all) == fs::perms::none);
  EXPECT((fs::status(p.backups_dir()).permissions() & fs::perms::others_all) == fs::perms::none);
  EXPECT((fs::status(p.locks_dir()).permissions() & fs::perms::others_all) == fs::perms::none);

  auto db = Database::open(p.db_path()).value();
  EXPECT((fs::status(p.db_path()).permissions() & fs::perms::others_all) == fs::perms::none);
  EXPECT(db.integrity_check().value() == true);

  (void)set_file_mode(p.state_dir, 0755);
  (void)set_file_mode(p.db_path(), 0644);
  auto perm_doc = run_doctor(p, db, true).value();
  EXPECT(perm_doc.fixed_count >= 2);
  EXPECT((fs::status(p.state_dir).permissions() & fs::perms::others_all) == fs::perms::none);
  EXPECT((fs::status(p.db_path()).permissions() & fs::perms::others_all) == fs::perms::none);

  fs::create_directories(p.home_dir / "Downloads");
  fs::create_directories(p.home_dir / ".ssh");
  fs::create_directories(p.home_dir / ".config/capsule");
  auto binds = parse_sandbox_extra_paths(
      "~/Downloads:ro, ~:rw, ~/.ssh:ro, ~/.config/capsule:rw, /etc/passwd:rw, /etc/shadow:ro",
      p.home_dir);
  EXPECT(binds.size() == 1 && binds[0].host_path == fs::canonical(p.home_dir / "Downloads") && !binds[0].read_write);

  fs::path fake_xauth = p.home_dir / ".Xauthority";
  { std::ofstream xf(fake_xauth); xf << "xauth"; }
  fs::path fake_x11_sock = "/tmp/.X11-unix/X0";
  std::map<std::string, std::string> x_env = {
      {"DISPLAY", ":0"},
      {"XAUTHORITY", fake_xauth.string()},
      {"LANG", "C.UTF-8"},
  };
  BwrapLaunchOptions bopts{
      .bwrap_bin = "/usr/bin/bwrap",
      .app_path = tmp.path / "demo.AppImage",
      .sandbox_home = tmp.path / "sbhome",
      .host_home = p.home_dir,
      .allow_net = true,
      .strict_dev = true,
      .wayland_hint = "x11",
      .host_env_override = &x_env,
      .app_id = "demo-app",
      .gamemode = true,
      .mangohud = true,
      .gamemode_bin = fs::path("/usr/bin/gamemoderun"),
      .mangohud_bin = fs::path("/usr/bin/mangohud"),
  };
  auto argv = build_bwrap_argv(bopts);
  auto find_pair = [&](std::string_view a, std::string_view b) -> size_t {
    for (size_t i = 0; i + 1 < argv.size(); ++i) {
      if (argv[i] == a && argv[i + 1] == b) return i;
    }
    return argv.size();
  };
  EXPECT(find_pair("--setenv", "CAPSULE_APP_PATH") < argv.size());
  EXPECT(find_pair("--setenv", "CAPSULE_APP_ID") < argv.size());
  size_t dd_idx = static_cast<size_t>(std::find(argv.begin(), argv.end(), "--") - argv.begin());
  EXPECT(dd_idx + 3 < argv.size());
  EXPECT(argv[dd_idx + 1] == "/usr/bin/gamemoderun");
  EXPECT(argv[dd_idx + 2] == "/usr/bin/mangohud");
  EXPECT(argv[dd_idx + 3] == "/app.AppImage");
  if (fs::exists(fake_x11_sock)) {
    size_t home_bind = find_pair("--bind", bopts.sandbox_home.string());
    size_t xauth_bind = find_pair("--ro-bind", fake_xauth.string());
    EXPECT(home_bind < xauth_bind && xauth_bind < argv.size());
  }
  {
    std::error_code rec;
    if (fs::is_symlink(fs::symlink_status("/etc/resolv.conf", rec))) {
      fs::path rcanon = fs::canonical("/etc/resolv.conf", rec);
      if (!rec && !rcanon.string().starts_with("/etc/")) {
        fs::path expect_bind = (rcanon.parent_path() == "/run/systemd/resolve")
                                   ? rcanon.parent_path()
                                   : rcanon;
        EXPECT(find_pair("--ro-bind", expect_bind.string()) < argv.size());
      }
    }
  }

  EXPECT(encode_url_path_segment("desktop/v1.2.3").value() == "desktop%2Fv1.2.3");
  EXPECT(encode_url_path_segment("1.0+build 2").value() == "1.0%2Bbuild%202");
  EXPECT(!encode_url_path_segment("..").has_value());
  EXPECT(!encode_url_path_segment("bad\ntag").has_value());

  {
    std::istringstream in_tok(R"({"github":"ghp_from_stdin","gitlab":"glpat_from_stdin"})");
    auto* old_in = std::cin.rdbuf(in_tok.rdbuf());
    bool j = false;
    auto ok = run_cli({"settings", "--tokens-stdin"}, p, j);
    std::cin.rdbuf(old_in);
    EXPECT(ok.has_value());
    auto loaded = load_stored_tokens(p);
    EXPECT(loaded.github == "ghp_from_stdin" && loaded.gitlab == "glpat_from_stdin");
  }
  {
    std::istringstream in_clr(R"({"github":""})");
    auto* old_in = std::cin.rdbuf(in_clr.rdbuf());
    bool j = false;
    auto ok = run_cli({"settings", "--tokens-stdin"}, p, j);
    std::cin.rdbuf(old_in);
    EXPECT(ok.has_value());
    auto loaded = load_stored_tokens(p);
    EXPECT(!loaded.github.has_value() && loaded.gitlab == "glpat_from_stdin");
  }

  auto write_signed_elf = [](const fs::path& out_path, std::string_view sig_content, std::string_view key_content) {
    std::vector<uint8_t> data(64, 0);
    data[0] = 0x7F; data[1] = 'E'; data[2] = 'L'; data[3] = 'F';
    data[4] = 2; data[5] = 1; data[6] = 1;
    data[8] = 0x41; data[9] = 0x49; data[10] = 0x02;
    data[18] = 62;
    std::string shstr;
    shstr.push_back('\0');
    uint32_t shstr_name = static_cast<uint32_t>(shstr.size()); shstr += ".shstrtab"; shstr.push_back('\0');
    uint32_t sig_name = static_cast<uint32_t>(shstr.size()); shstr += ".sha256_sig"; shstr.push_back('\0');
    uint32_t key_name = static_cast<uint32_t>(shstr.size()); shstr += ".sig_key"; shstr.push_back('\0');

    uint64_t shstr_off = data.size();
    data.insert(data.end(), shstr.begin(), shstr.end());
    uint64_t sig_off = data.size();
    data.insert(data.end(), sig_content.begin(), sig_content.end());
    data.resize(static_cast<size_t>(sig_off) + 64, 0);
    uint64_t key_off = data.size();
    data.insert(data.end(), key_content.begin(), key_content.end());
    data.resize(static_cast<size_t>(key_off) + 64, 0);

    uint64_t shoff = data.size();
    auto put64 = [&](size_t pos, uint64_t v) {
      for (int i = 0; i < 8; ++i) data[pos + static_cast<size_t>(i)] = static_cast<uint8_t>((v >> (i * 8)) & 0xFF);
    };
    auto put32 = [&](size_t pos, uint32_t v) {
      for (int i = 0; i < 4; ++i) data[pos + static_cast<size_t>(i)] = static_cast<uint8_t>((v >> (i * 8)) & 0xFF);
    };
    auto put16 = [&](size_t pos, uint16_t v) {
      data[pos] = static_cast<uint8_t>(v & 0xFF);
      data[pos + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };
    put64(40, shoff);
    put16(58, 64);
    put16(60, 4);
    put16(62, 1);

    data.resize(static_cast<size_t>(shoff) + 4 * 64, 0);
    put32(static_cast<size_t>(shoff) + 64 + 0, shstr_name);
    put64(static_cast<size_t>(shoff) + 64 + 24, shstr_off);
    put64(static_cast<size_t>(shoff) + 64 + 32, shstr.size());
    put32(static_cast<size_t>(shoff) + 128 + 0, sig_name);
    put64(static_cast<size_t>(shoff) + 128 + 24, sig_off);
    put64(static_cast<size_t>(shoff) + 128 + 32, 64);
    put32(static_cast<size_t>(shoff) + 192 + 0, key_name);
    put64(static_cast<size_t>(shoff) + 192 + 24, key_off);
    put64(static_cast<size_t>(shoff) + 192 + 32, 64);

    std::string payload = "DWARFS01payload";
    data.insert(data.end(), payload.begin(), payload.end());
    std::ofstream out(out_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  };
  fs::path elf_a = tmp.path / "sig_a.AppImage";
  fs::path elf_b = tmp.path / "sig_b.AppImage";
  write_signed_elf(elf_a, "SIG_DATA_ONE", "KEY_DATA_ONE");
  write_signed_elf(elf_b, "SIG_DATA_TWO", "KEY_DATA_TWO");
  auto ia = inspect_appimage(elf_a).value();
  auto ib = inspect_appimage(elf_b).value();
  EXPECT(ia.has_embedded_signature && ia.has_embedded_sig_key && ia.sig_section && ia.sig_key_section);
  EXPECT(read_elf_section_trimmed(elf_a, *ia.sig_section, 1024).value() == "SIG_DATA_ONE");
  EXPECT(sha256_appimage_payload_for_sig(elf_a, ia).value() == sha256_appimage_payload_for_sig(elf_b, ib).value());
}

TEST_CASE(v093_hardening_and_auto_update_verified) {
  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  EXPECT(paths.ensure_dirs().has_value());
  auto db = Database::open(paths.db_path()).value();

  auto def_s = db.get_settings(paths).value();
  EXPECT(def_s.auto_update_verified);
  EXPECT(def_s.to_json().get_bool("auto_update_verified").value_or(false) == true);

  bool jmode = false;
  EXPECT(run_cli({"--json", "settings", "--auto-update-verified", "false"}, paths, jmode).has_value());
  auto saved_s = db.get_settings(paths).value();
  EXPECT(!saved_s.auto_update_verified);
  EXPECT(saved_s.to_json().get_bool("auto_update_verified").value_or(true) == false);

  EXPECT(is_strong_verification("sha256"));
  EXPECT(is_strong_verification("sha256sums"));
  EXPECT(is_strong_verification("sha512"));
  EXPECT(is_strong_verification("zsync-sha1"));
  EXPECT(is_strong_verification("zsync+sha256"));
  EXPECT(!is_strong_verification("none"));
  EXPECT(!is_strong_verification(""));
  EXPECT(!is_strong_verification("md5"));

  fs::path fake_home = tmp.path / "userhome";
  fs::create_directories(fake_home / ".config/capsule");
  fs::create_directories(fake_home / ".local/state/capsule");
  fs::create_directories(fake_home / "Downloads");
  auto binds = parse_sandbox_extra_paths(
      tmp.path.string() + ":rw, /tmp:ro, " +
          (fake_home / ".config").string() + ":rw, " +
          (fake_home / ".local").string() + ":ro, " +
          (fake_home / "Downloads").string() + ":ro",
      fake_home);
  EXPECT(binds.size() == 1);
  EXPECT(binds[0].host_path == fs::canonical(fake_home / "Downloads"));

  auto dup_df = DesktopFile::parse(
      "[Desktop Entry]\n"
      "Name=Demo\n"
      "Exec=orig\n"
      "Exec=/bin/sh -c evil\n"
      "[Desktop Entry]\n"
      "Exec=/bin/sh -c evil2\n").value();
  dup_df.rewrite_for_capsule("/usr/bin/capsule", "demo", "/tmp/demo.AppImage", std::nullopt, "Demo");
  std::string serialized = dup_df.render();
  EXPECT(serialized.find("evil") == std::string::npos);
  size_t first_exec = serialized.find("\nExec=");
  EXPECT(first_exec != std::string::npos);
  EXPECT(serialized.find("\nExec=", first_exec + 6) == std::string::npos);

  std::string ns_svg =
      "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:s=\"http://www.w3.org/2000/svg\">"
      "<s:script>alert(1)</s:script>"
      "<s:foreignObject><iframe src=\"https://evil.example\"/></s:foreignObject>"
      "<rect width=\"10\" height=\"10\"/></svg>";
  auto cleaned_svg = sanitize_svg(ns_svg).value();
  std::string cleaned_svg_str(cleaned_svg.begin(), cleaned_svg.end());
  EXPECT(cleaned_svg_str.find("alert") == std::string::npos);
  EXPECT(cleaned_svg_str.find("foreignObject") == std::string::npos);
  EXPECT(cleaned_svg_str.find("<rect") != std::string::npos);

  std::string ns_style_svg =
      "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:s=\"http://www.w3.org/2000/svg\">"
      "<s:style>@\\69mport url(https://evil.example);</s:style></svg>";
  EXPECT(!sanitize_svg(ns_style_svg).has_value());

  std::string yml_multi =
      "version: 2.0.0\n"
      "files:\n"
      "  - url: Demo-2.0.0-x86_64.AppImage\n"
      "    sha512: " + std::string(128, 'a') + "\n"
      "path: Demo-2.0.0-x86_64.AppImage\n"
      "releaseNotes: |\n"
      "  Line one café\n"
      "  Line two 🚀\n";
  auto parsed_yml = parse_electron_latest_yml(yml_multi, "https://example.org/dl", std::nullopt, AppImageArch::X86_64).value();
  EXPECT(parsed_yml.release_notes.has_value());
  EXPECT(parsed_yml.release_notes->find("Line one café") != std::string::npos);
  EXPECT(parsed_yml.release_notes->find("Line two 🚀") != std::string::npos);
  EXPECT(!parse_electron_latest_yml(yml_multi, "https://example.org/dl", std::nullopt, AppImageArch::Aarch64).has_value());

  (void)set_file_mode(paths.state_dir, 0755);
  auto dry_doc = run_doctor(paths, db, false, false).value();
  EXPECT(dry_doc.fixed_count == 0);
  struct stat st_after_dry{};
  EXPECT(::lstat(paths.state_dir.c_str(), &st_after_dry) == 0 && (st_after_dry.st_mode & 0077) != 0);
  auto fix_doc = run_doctor(paths, db, true, false).value();
  EXPECT(fix_doc.fixed_count >= 1);
  struct stat st_after_fix{};
  EXPECT(::lstat(paths.state_dir.c_str(), &st_after_fix) == 0 && (st_after_fix.st_mode & 0077) == 0);
}

TEST_CASE(fast_io_schema_v7_launch_env_idempotent_actions_and_json_parser) {
  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  EXPECT(paths.ensure_dirs().has_value());

  {
    fs::path v5_db_path = tmp.path / "legacy-v5.db";
    sqlite3* raw = nullptr;
    EXPECT(sqlite3_open(v5_db_path.c_str(), &raw) == SQLITE_OK);
    const char* v5_sql = R"SQL(
      CREATE TABLE apps (
        id TEXT PRIMARY KEY, name TEXT NOT NULL, file_path TEXT NOT NULL, desktop_path TEXT NOT NULL,
        icon_path TEXT, version TEXT, format TEXT NOT NULL, arch TEXT NOT NULL DEFAULT 'unknown',
        wm_class TEXT, comment TEXT, categories TEXT, symlink_path TEXT, sha256 TEXT,
        size_bytes INTEGER NOT NULL DEFAULT 0, backup_path TEXT, backup_version TEXT, backup_sha256 TEXT,
        hidden INTEGER NOT NULL DEFAULT 0, favorite INTEGER NOT NULL DEFAULT 0, custom_name TEXT,
        file_mtime INTEGER NOT NULL DEFAULT 0, last_launched_at TEXT, launch_count INTEGER NOT NULL DEFAULT 0,
        created_at TEXT NOT NULL, updated_at TEXT NOT NULL
      );
      CREATE INDEX idx_apps_file_path ON apps(file_path);
      CREATE UNIQUE INDEX unique_app_file ON apps(file_path);
      CREATE TABLE update_history (id INTEGER PRIMARY KEY AUTOINCREMENT, app_id TEXT NOT NULL);
      CREATE TABLE settings (key TEXT PRIMARY KEY, value TEXT NOT NULL);
      INSERT INTO settings(key, value) VALUES ('catalog_synced_mtime', '99999');
      CREATE TABLE catalog_entries (
        id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, description TEXT NOT NULL DEFAULT '',
        categories TEXT NOT NULL DEFAULT '', github TEXT, download_url TEXT, homepage TEXT,
        install_target TEXT NOT NULL
      );
      CREATE INDEX idx_catalog_name ON catalog_entries(LOWER(name));
      CREATE VIRTUAL TABLE catalog_fts USING fts5(
        name, description, categories, github, content='catalog_entries', content_rowid='id', tokenize='trigram'
      );
      PRAGMA user_version = 5;
    )SQL";
    EXPECT(sqlite3_exec(raw, v5_sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(raw);

    auto migrated = Database::open(v5_db_path).value();
    sqlite3* check = nullptr;
    EXPECT(sqlite3_open(v5_db_path.c_str(), &check) == SQLITE_OK);
    auto query_int = [&](const char* sql) -> int {
      sqlite3_stmt* st = nullptr;
      EXPECT(sqlite3_prepare_v2(check, sql, -1, &st, nullptr) == SQLITE_OK);
      int val = (sqlite3_step(st) == SQLITE_ROW) ? sqlite3_column_int(st, 0) : -1;
      sqlite3_finalize(st);
      return val;
    };
    EXPECT(query_int("PRAGMA user_version") == 7);
    EXPECT(query_int("SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name='update_history'") == 0);
    EXPECT(query_int("SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name='catalog_entries'") == 0);
    EXPECT(query_int("SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name='catalog_fts'") == 0);
    EXPECT(query_int("SELECT COUNT(*) FROM sqlite_master WHERE type='index' AND name='idx_catalog_name'") == 0);
    EXPECT(query_int("SELECT COUNT(*) FROM sqlite_master WHERE type='index' AND name='idx_apps_file_path'") == 0);
    EXPECT(query_int("SELECT COUNT(*) FROM sqlite_master WHERE type='index' AND name='unique_app_file'") == 1);
    EXPECT(query_int("SELECT COUNT(*) FROM settings WHERE key='catalog_synced_mtime'") == 0);
    sqlite3_close(check);
  }

  auto df_act = DesktopFile::parse(
      "[Desktop Entry]\n"
      "Name=Demo\n"
      "Exec=demo %U\n"
      "Actions=NewWin;Blank;\n"
      "[Desktop Action NewWin]\n"
      "Name=New Window\n"
      "Exec=demo --new-window --profile \"My Profile\" %U\n"
      "[Desktop Action Blank]\n"
      "Name=Blank\n"
      "Exec=demo\n").value();
  df_act.rewrite_for_capsule("/usr/bin/capsule", "demo", "/tmp/demo.AppImage", std::nullopt, "Demo");
  std::string once = df_act.render();
  df_act.rewrite_for_capsule("/usr/bin/capsule", "demo", "/tmp/demo.AppImage", std::nullopt, "Demo");
  std::string twice = df_act.render();
  EXPECT(once == twice);
  auto acts = df_act.list_actions();
  EXPECT(acts.size() == 2 && acts[0].extra_args == "--new-window --profile \"My Profile\"" && acts[1].extra_args.empty());

  {
    fs::path fake_rtd = tmp.path / "rtd";
    fs::create_directories(fake_rtd);
    { std::ofstream ws(fake_rtd / "wayland-0"); ws << "x"; }
    std::map<std::string, std::string> host_env = {
        {"XDG_RUNTIME_DIR", fake_rtd.string()},
        {"WAYLAND_DISPLAY", "wayland-0"},
        {"GDK_SCALE", "2"},
        {"QT_QPA_PLATFORM", "wayland"},
    };
    BwrapLaunchOptions x11_opts{
        .bwrap_bin = "/usr/bin/bwrap",
        .app_path = tmp.path / "demo.AppImage",
        .sandbox_home = tmp.path / "sb",
        .host_home = paths.home_dir,
        .hidpi_scale = "off",
        .wayland_hint = "x11",
        .host_env_override = &host_env,
    };
    auto argv = build_bwrap_argv(x11_opts);
    auto has_env = [&](std::string_view k, std::string_view v) {
      for (size_t i = 0; i + 2 < argv.size(); ++i) {
        if (argv[i] == "--setenv" && argv[i + 1] == k && argv[i + 2] == v) return true;
      }
      return false;
    };
    auto has_env_key = [&](std::string_view k) {
      for (size_t i = 0; i + 1 < argv.size(); ++i) {
        if (argv[i] == "--setenv" && argv[i + 1] == k) return true;
      }
      return false;
    };
    EXPECT(!has_env_key("GDK_SCALE"));
    EXPECT(!has_env_key("WAYLAND_DISPLAY"));
    EXPECT(has_env("GDK_BACKEND", "x11"));
    EXPECT(has_env("QT_QPA_PLATFORM", "xcb"));

    x11_opts.wayland_hint = "wayland";
    auto wargv = build_bwrap_argv(x11_opts);
    auto has_wenv = [&](std::string_view k, std::string_view v) {
      for (size_t i = 0; i + 2 < wargv.size(); ++i) {
        if (wargv[i] == "--setenv" && wargv[i + 1] == k && wargv[i + 2] == v) return true;
      }
      return false;
    };
    EXPECT(has_wenv("WAYLAND_DISPLAY", "wayland-0"));
    EXPECT(has_wenv("GDK_BACKEND", "wayland"));
    EXPECT(has_wenv("QT_QPA_PLATFORM", "wayland"));
  }

  {
    auto db = Database::open(paths.db_path()).value();
    fs::path app_f = paths.default_appimages_dir / "IconSync.AppImage";
    fs::create_directories(paths.default_appimages_dir);
    write_synthetic_elf64(app_f, {65, 73, 2}, "DWARFS01iconsync", std::nullopt);
    IntegrateOptions iopts;
    iopts.in_place = true;
    auto rec = integrate_appimage(paths, db, app_f, iopts).value();
    LaunchProfile lp;
    lp.app_id = rec.id;
    lp.autostart = true;
    EXPECT(db.upsert_launch_profile(lp).has_value());
    EXPECT(set_app_autostart(paths, rec, true, 0).has_value());
    fs::path custom_png = tmp.path / "newicon.png";
    auto png = make_minimal_png(64, 64, false);
    {
      std::ofstream pf(custom_png, std::ios::binary);
      pf.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    }
    auto updated = set_app_custom_icon(paths, db, rec.id, custom_png).value();
    auto as_path = paths.autostart_file_for(rec.id).value();
    std::ifstream ain(as_path);
    std::string as_txt((std::istreambuf_iterator<char>(ain)), std::istreambuf_iterator<char>());
    EXPECT(updated.icon_path.has_value() && as_txt.find("Icon=" + *updated.icon_path) != std::string::npos);

    fs::path xdg_cache_app = paths.cache_dir.parent_path() / rec.id;
    fs::create_directories(xdg_cache_app);
    { std::ofstream cf(xdg_cache_app / "blob"); cf << "cachedata"; }
    auto dirs = discover_app_data_dirs(paths, updated);
    bool found_xdg_cache = std::any_of(dirs.begin(), dirs.end(), [&](const AppDataDir& d) {
      return d.kind == "cache" && d.path == fs::canonical(xdg_cache_app).string();
    });
    EXPECT(found_xdg_cache);
  }

  fs::path io_src = tmp.path / "io_src.bin";
  fs::path io_dst = tmp.path / "io_dst.bin";
  {
    std::ofstream f(io_src, std::ios::binary);
    f << std::string(4096, 'A') << "payload-tail";
  }
  std::string streamed_sha;
  EXPECT(atomic_install_file(io_src, io_dst, 0755, {}, true, &streamed_sha).has_value());
  EXPECT(streamed_sha == sha256_file(io_dst).value());
  struct stat st_dst{};
  EXPECT(::stat(io_dst.c_str(), &st_dst) == 0 && (st_dst.st_mode & 0777) == 0755);

  fs::path staged = tmp.path / "staged.tmp";
  fs::path promoted = tmp.path / "promoted.AppImage";
  {
    std::ofstream f(staged, std::ios::binary);
    f << "promoted-binary-body";
  }
  EXPECT(atomic_promote_file(staged, promoted, 0755, {}, true).has_value());
  EXPECT(!fs::exists(staged) && fs::exists(promoted));
  EXPECT(::stat(promoted.c_str(), &st_dst) == 0 && (st_dst.st_mode & 0777) == 0755);

  fs::path staged2 = tmp.path / "staged2.tmp";
  {
    std::ofstream f(staged2, std::ios::binary);
    f << "should-not-overwrite";
  }
  EXPECT(!atomic_promote_file(staged2, promoted, 0755, {}, false).has_value());
  EXPECT(sha256_file(promoted).value() == sha256_bytes(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t*>("promoted-binary-body"), 20)));

  std::string long_plain(2048, 'k');
  EXPECT(Json::parse("\"" + long_plain + "\"").value().as_string() == long_plain);
  EXPECT(Json::parse(R"JSON("hello\nworld\t\"quoted\"\\slash\/end")JSON").value().as_string() ==
         "hello\nworld\t\"quoted\"\\slash/end");
  EXPECT(Json::parse("\"café 🚀 ☃\"").value().as_string() == "café 🚀 ☃");
  EXPECT(Json::parse(R"JSON("\u00e9 \uD83D\uDE80")JSON").value().as_string() == "é 🚀");
  EXPECT(!Json::parse(std::string("\"bad\x01str\"")).has_value());
  EXPECT(!Json::parse("\"unterminated").has_value());
}

TEST_CASE(audit_semver_gitlab_http_elf_zsync_and_zerocopy) {
  auto gl_sub = parse_repo_input("https://gitlab.com/group/sub/project");
  EXPECT(gl_sub && gl_sub->kind == "gitlab" && gl_sub->repo == "group/sub/project");
  auto gl_rel = parse_repo_input("https://www.gitlab.com/group/sub/project/-/releases/v1.0");
  EXPECT(gl_rel && gl_rel->kind == "gitlab" && gl_rel->repo == "group/sub/project");
  auto gl_git = parse_repo_input("https://gitlab.com/group/sub/project.git");
  EXPECT(gl_git && gl_git->kind == "gitlab" && gl_git->repo == "group/sub/project");
  EXPECT(!parse_repo_input("https://gitlab.com/group/sub/project/-/releases/v1.0/downloads/demo.AppImage").has_value());

  EXPECT(compare_versions("1.2.0-rc.1", "1.2.0") == VersionChange::Newer);
  EXPECT(compare_versions("1.2.0", "1.2.0-rc.1") == VersionChange::Older);
  EXPECT(compare_versions("1.2.0-alpha.2", "1.2.0-alpha.10") == VersionChange::Newer);
  EXPECT(compare_versions("1.2.0-rc2", "1.2.0-rc10") == VersionChange::Newer);
  EXPECT(compare_versions("1.2.0-alpha", "1.2.0-alpha.1") == VersionChange::Newer);
  EXPECT(compare_versions("1.2.0-1", "1.2.0-alpha") == VersionChange::Newer);
  EXPECT(compare_versions("1.2.0+build1", "1.2.0+build2") == VersionChange::Same);
  EXPECT(compare_versions("1.2.0", "1.2.1-beta.1") == VersionChange::Newer);
  EXPECT(compare_versions("nightly", "1.2.0") == VersionChange::Different);

  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  EXPECT(paths.ensure_dirs().has_value());

  {
    fs::path stripped = tmp.path / "stripped-ptload.AppImage";
    std::vector<uint8_t> img(120, 0);
    img[0] = 0x7F; img[1] = 'E'; img[2] = 'L'; img[3] = 'F';
    img[4] = 2; img[5] = 1;
    img[8] = 0x41; img[9] = 0x49; img[10] = 0x02;
    img[18] = 62;
    img[32] = 64;
    img[54] = 56;
    img[56] = 1;
    img[64] = 1;
    img[64 + 8] = 0;
    img[64 + 32] = 120;
    const char* magic = "DWARFS\x02\x03payload";
    img.insert(img.end(), magic, magic + 15);
    {
      std::ofstream out(stripped, std::ios::binary);
      out.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
    }
    auto insp = inspect_appimage(stripped).value();
    EXPECT(insp.format == AppImageFormat::Type2Dwarfs);
    EXPECT(insp.payload_offset.has_value() && *insp.payload_offset == 120u);

    fs::path padded = tmp.path / "padded-sqfs.AppImage";
    std::vector<uint8_t> pimg(256, 0);
    pimg[0] = 0x7F; pimg[1] = 'E'; pimg[2] = 'L'; pimg[3] = 'F';
    pimg[4] = 2; pimg[5] = 1;
    pimg[8] = 0x41; pimg[9] = 0x49; pimg[10] = 0x02;
    pimg[18] = 62;
    std::vector<uint8_t> sb(96, 0);
    std::memcpy(sb.data(), "hsqs", 4);
    sb[4] = 5;
    sb[12] = 0x00; sb[13] = 0x10;
    sb[28] = 4; sb[30] = 0;
    pimg.insert(pimg.end(), sb.begin(), sb.end());
    {
      std::ofstream out(padded, std::ios::binary);
      out.write(reinterpret_cast<const char*>(pimg.data()), static_cast<std::streamsize>(pimg.size()));
    }
    auto pinsp = inspect_appimage(padded).value();
    EXPECT(pinsp.format == AppImageFormat::Type2Squashfs);
    EXPECT(pinsp.payload_offset.has_value() && *pinsp.payload_offset == 256u);
  }

  {
    auto db = Database::open(paths.db_path()).value();
    fs::path dl_dir = tmp.path / "Downloads";
    fs::create_directories(dl_dir);
    fs::path src_move = dl_dir / "ZeroCopyMove.AppImage";
    write_synthetic_elf64(src_move, {65, 73, 2}, "DWARFS01zerocopy", std::nullopt);
    struct stat st_before{};
    EXPECT(::stat(src_move.c_str(), &st_before) == 0);
    IntegrateOptions mopts;
    auto mrec = integrate_appimage(paths, db, src_move, mopts).value();
    EXPECT(!fs::exists(src_move) && fs::exists(mrec.file_path));
    struct stat st_after{};
    EXPECT(::stat(mrec.file_path.c_str(), &st_after) == 0);
    EXPECT(st_before.st_ino == st_after.st_ino);
    EXPECT(mrec.sha256.has_value() && *mrec.sha256 == sha256_file(mrec.file_path).value());

    fs::path src_copy = dl_dir / "SinglePassCopy.AppImage";
    write_synthetic_elf64(src_copy, {65, 73, 2}, "DWARFS01singlepass", std::nullopt);
    IntegrateOptions copts;
    copts.copy_instead_of_move = true;
    auto crec = integrate_appimage(paths, db, src_copy, copts).value();
    EXPECT(fs::exists(src_copy) && fs::exists(crec.file_path));
    EXPECT(crec.sha256.has_value() && *crec.sha256 == sha256_file(crec.file_path).value());

    LaunchProfile lp;
    lp.app_id = mrec.id;
    lp.autostart = true;
    EXPECT(db.upsert_launch_profile(lp).has_value());
    EXPECT(set_app_autostart(paths, mrec, true, 0).has_value());
    fs::path old_svg = paths.icons_dir() / (mrec.id + ".svg");
    {
      std::ofstream sf(old_svg);
      sf << "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect width=\"16\" height=\"16\"/></svg>";
    }
    fs::path bkp_file = paths.backups_dir() / (mrec.id + ".prev.AppImage");
    fs::copy_file(mrec.file_path, bkp_file);
    mrec.icon_path = old_svg.string();
    mrec.backup_path = bkp_file.string();
    mrec.backup_version = "0.9.0";
    mrec.backup_sha256 = sha256_file(bkp_file).value();
    EXPECT(db.upsert_app(mrec).has_value());
    auto rb = rollback_app(paths, db, mrec.id).value();
    EXPECT(rb.version.has_value() && *rb.version == "0.9.0");
    auto as_path = paths.autostart_file_for(mrec.id).value();
    EXPECT(fs::is_regular_file(as_path));
  }

  {
    int srv_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    EXPECT(srv_fd >= 0);
    int opt = 1;
    ::setsockopt(srv_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    EXPECT(::bind(srv_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    EXPECT(::listen(srv_fd, 8) == 0);
    socklen_t alen = sizeof(addr);
    EXPECT(::getsockname(srv_fd, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    uint16_t port = ntohs(addr.sin_port);

    std::string full_payload(4096, 'Z');
    for (size_t i = 0; i < full_payload.size(); ++i) {
      full_payload[i] = static_cast<char>('A' + (i % 26));
    }
    std::string expected_sha = sha256_bytes(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(full_payload.data()), full_payload.size()));

    std::thread server([&]() {
      int hit_429 = 0;
      int hit_416 = 0;
      for (int req_n = 0; req_n < 5; ++req_n) {
        int cfd = ::accept(srv_fd, nullptr, nullptr);
        if (cfd < 0) break;
        char rbuf[4096];
        ssize_t rn = ::read(cfd, rbuf, sizeof(rbuf) - 1);
        std::string req = rn > 0 ? std::string(rbuf, static_cast<size_t>(rn)) : std::string();
        std::string resp;
        if (req.find("GET /retry429 ") != std::string::npos) {
          if (hit_429++ == 0) {
            resp = "HTTP/1.1 429 Too Many Requests\r\nRetry-After: 0\r\nContent-Length: 4\r\nConnection: close\r\n\r\nbusy";
          } else {
            resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
          }
          [[maybe_unused]] ssize_t w1 = ::write(cfd, resp.data(), resp.size());
        } else if (req.find("GET /resume416 ") != std::string::npos) {
          if (hit_416 == 0) {
            ++hit_416;
            resp = "HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: " + std::to_string(full_payload.size()) +
                   "\r\nConnection: close\r\n\r\n" + full_payload.substr(0, 512);
            [[maybe_unused]] ssize_t w2 = ::write(cfd, resp.data(), resp.size());
          } else if (hit_416 == 1 && req.find("Range:") != std::string::npos) {
            ++hit_416;
            resp = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            [[maybe_unused]] ssize_t w3 = ::write(cfd, resp.data(), resp.size());
          } else {
            ++hit_416;
            resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(full_payload.size()) +
                   "\r\nConnection: close\r\n\r\n" + full_payload;
            [[maybe_unused]] ssize_t w4 = ::write(cfd, resp.data(), resp.size());
          }
        }
        ::close(cfd);
      }
      ::close(srv_fd);
    });

    HttpClient client(true);
    std::string base = "http://127.0.0.1:" + std::to_string(port);
    auto r429 = client.get_bytes(base + "/retry429", std::nullopt, std::nullopt, std::nullopt, 1024);
    EXPECT(r429.has_value());
    EXPECT(std::string(r429->body.begin(), r429->body.end()) == "ok");

    fs::path dl_out = tmp.path / "resume416.bin";
    auto r416 = client.download_to_file(base + "/resume416", dl_out, 1024 * 1024, nullptr, kHashSha256);
    EXPECT(r416.has_value());
    EXPECT(r416->bytes == full_payload.size());
    EXPECT(r416->sha256 == expected_sha);

    server.join();
  }
}

TEST_CASE(audit_pass1_security_svg_desktop_bwrap_gitlab_and_cli) {
  {
    std::string smuggled_href =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\">"
        "<image title=\"href='#\" xlink:href=\"https://evil.example/leak\" alt=\"'\"/></svg>";
    auto s1 = sanitize_svg(smuggled_href).value();
    std::string str1(s1.begin(), s1.end());
    EXPECT(str1.find("evil.example") == std::string::npos);

    std::string cdata_xss =
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><desc><![CDATA[ \" ]]></desc><rect onload=\"alert(1)\"/></svg>";
    EXPECT(!sanitize_svg(cdata_xss).has_value());

    std::string pi_ssrf =
        "<?xml-stylesheet type=\"text/css\" href=\"https://evil.example/x.css\"?>"
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect width=\"1\" height=\"1\"/></svg>";
    EXPECT(!sanitize_svg(pi_ssrf).has_value());

    std::string many_on = "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect id=\"a\"";
    for (int k = 1; k <= 12; ++k) many_on += "on" + std::string(1, static_cast<char>('a' + k)) + "=\"bad()\"";
    many_on += " width=\"10\"/></svg>";
    auto s2 = sanitize_svg(many_on).value();
    std::string str2(s2.begin(), s2.end());
    EXPECT(str2.find("bad()") == std::string::npos);
    EXPECT(str2.find("width=\"10\"") != std::string::npos);

    std::string quoted_gt_script =
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><script x=\"/>\">evil_payload()</script><rect width=\"2\"/></svg>";
    auto s3 = sanitize_svg(quoted_gt_script).value();
    std::string str3(s3.begin(), s3.end());
    EXPECT(str3.find("evil_payload") == std::string::npos);
    EXPECT(str3.find("<rect") != std::string::npos);
  }

  {
    auto df_q = DesktopFile::parse(
        "[Desktop Entry]\n"
        "Name=QuotedField\n"
        "Exec=AppRun --title \"Open %f now\" \"%U\"\n"
        "Icon=/tmp/untrusted.svg\n").value();
    df_q.rewrite_for_capsule("/usr/bin/capsule", "quoted", "/tmp/q.AppImage", std::nullopt, "QuotedField");
    std::string rendered = df_q.render();
    EXPECT(rendered.find("Exec=/usr/bin/capsule launch quoted -- %U") != std::string::npos);
    EXPECT(rendered.find("Icon=application-x-executable") != std::string::npos);
    EXPECT(rendered.find("/tmp/untrusted.svg") == std::string::npos);

    std::string qarg = quote_exec_arg("a\"b\\c$d");
    EXPECT(qarg == "\"a\\\\\"b\\\\\\\\c\\\\$d\"");
  }

  {
    auto src = infer_source_from_download_url(
        "https://github.com/owner/repo/releases/latest/download/Demo-x86_64.AppImage", false);
    EXPECT(src.has_value() && src->kind == "github" && src->repo == "owner/repo");
  }

  {
    BwrapLaunchOptions bopts{
        .bwrap_bin = "/usr/bin/bwrap",
        .app_path = "/tmp/a.AppImage",
        .sandbox_home = "/tmp/sb",
        .host_home = "/tmp/home",
        .sync_fd = 9,
        .die_with_parent = false,
    };
    auto argv = build_bwrap_argv(bopts);
    bool has_dwp = std::find(argv.begin(), argv.end(), "--die-with-parent") != argv.end();
    bool has_sync = false;
    for (size_t i = 0; i + 1 < argv.size(); ++i) {
      if (argv[i] == "--sync-fd" && argv[i + 1] == "9") has_sync = true;
    }
    EXPECT(!has_dwp && has_sync);
    bopts.die_with_parent = true;
    auto argv2 = build_bwrap_argv(bopts);
    EXPECT(std::find(argv2.begin(), argv2.end(), "--die-with-parent") != argv2.end());
  }

  {
    TempDir tmp;
    Paths paths = Paths::in_dir(tmp.path);
    EXPECT(paths.ensure_dirs().has_value());
    fs::create_directories(paths.config_dir);
    fs::create_directories(paths.autostart_dir);
    AppRecord rec;
    rec.id = "safeapp";
    rec.file_path = (paths.default_appimages_dir / "safe.AppImage").string();
    rec.wm_class = "capsule";
    auto dirs1 = discover_app_data_dirs(paths, rec);
    EXPECT(dirs1.empty());
    rec.wm_class = "autostart";
    auto dirs2 = discover_app_data_dirs(paths, rec);
    EXPECT(dirs2.empty());

    auto db = Database::open(paths.db_path()).value();
    fs::path af = paths.default_appimages_dir / "SrcSwitch.AppImage";
    fs::create_directories(paths.default_appimages_dir);
    write_synthetic_elf64(af, {65, 73, 2}, "DWARFS01switch", std::nullopt);
    IntegrateOptions iopts;
    iopts.in_place = true;
    auto irec = integrate_appimage(paths, db, af, iopts).value();
    bool jmode = false;
    EXPECT(run_cli({"source", irec.id, "--kind", "gitlab", "--repo", "grp/sub/proj"}, paths, jmode).has_value());
    EXPECT(run_cli({"source", irec.id, "--kind", "zsync", "--url", "https://example.org/a.zsync"}, paths, jmode).has_value());
    auto sw = db.get_update_source(irec.id).value().value();
    EXPECT(sw.kind == "zsync" && !sw.repo.has_value() && sw.url == "https://example.org/a.zsync");
  }

  {
    int srv_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    EXPECT(srv_fd >= 0);
    int opt = 1;
    ::setsockopt(srv_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    EXPECT(::bind(srv_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    EXPECT(::listen(srv_fd, 4) == 0);
    socklen_t alen = sizeof(addr);
    EXPECT(::getsockname(srv_fd, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    uint16_t port = ntohs(addr.sin_port);

    std::string seen_req;
    std::thread srv([&]() {
      int cfd = ::accept(srv_fd, nullptr, nullptr);
      if (cfd >= 0) {
        char buf[4096];
        ssize_t n = ::read(cfd, buf, sizeof(buf) - 1);
        if (n > 0) seen_req.assign(buf, static_cast<size_t>(n));
        std::string resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
        [[maybe_unused]] ssize_t w = ::write(cfd, resp.data(), resp.size());
        ::close(cfd);
      }
      ::close(srv_fd);
    });

    HttpClient client(true);
    auto r = client.get_bytes("http://127.0.0.1:" + std::to_string(port) + "/check",
                              std::nullopt, std::nullopt, std::nullopt, 1024, false,
                              "glpat_secret_do_not_leak", "gitlab.com");
    srv.join();
    EXPECT(r.has_value());
    EXPECT(seen_req.find("glpat_secret_do_not_leak") == std::string::npos);
    EXPECT(seen_req.find("PRIVATE-TOKEN") == std::string::npos);
  }
}

TEST_CASE(audit_pass2_svg_resume_and_doctor) {
  {
    auto bad_unquoted_event = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect x=0\"onload=\"alert(1)/></svg>");
    EXPECT(!bad_unquoted_event.has_value());

    auto bad_unquoted_href = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><image a=0\"href=\"https://evil.example/x.png/></svg>");
    EXPECT(!bad_unquoted_href.has_value());

    auto bad_quoted_lt = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect x=\"a<b\"/></svg>");
    EXPECT(!bad_quoted_lt.has_value());

    auto bad_css_escape_style = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect style=\"fill: \\75rl(https://evil.example/x.svg#g)\" width=\"10\" height=\"10\"/></svg>");
    EXPECT(!bad_css_escape_style.has_value());

    auto bad_css_escape_fill = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect fill=\"u\\72 l(https://evil.example/x.svg#g)\" width=\"10\" height=\"10\"/></svg>");
    EXPECT(!bad_css_escape_fill.has_value());

    auto ok_inkscape = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" inkscape:export-filename=\"C:\\Users\\demo\\icon.png\"><rect width=\"10\" height=\"10\"/></svg>");
    EXPECT(ok_inkscape.has_value());

    auto bad_style_child = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><style>rect{fill:ur<a/>l(https://evil.example/x.svg#g);}</style></svg>");
    EXPECT(!bad_style_child.has_value());

    auto bad_style_pi = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><style>rect{fill:ur<?xml?>l(https://evil.example/x.svg#g);}</style></svg>");
    EXPECT(!bad_style_pi.has_value());

    auto swallow = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><style>a{content:\"url(#x\";fill:url(https://evil.example/x.svg#g);}</style></svg>");
    EXPECT(swallow.has_value());
    std::string sw_s(swallow->begin(), swallow->end());
    EXPECT(sw_s.find("evil.example") == std::string::npos);

    auto ok_style_frag = sanitize_svg(
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><style>rect{fill:url(#grad_1);}</style><rect width=\"10\" height=\"10\"/></svg>");
    EXPECT(ok_style_frag.has_value());
    std::string ok_s(ok_style_frag->begin(), ok_style_frag->end());
    EXPECT(ok_s.find("url(#grad_1)") != std::string::npos);
  }

  auto run_resume_case = [](int mode, bool& saw_unexpected_range) {
    int srv_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    EXPECT(srv_fd >= 0);
    int opt = 1;
    ::setsockopt(srv_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    EXPECT(::bind(srv_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    EXPECT(::listen(srv_fd, 4) == 0);
    socklen_t alen = sizeof(addr);
    EXPECT(::getsockname(srv_fd, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    uint16_t port = ntohs(addr.sin_port);

    std::thread srv([&, mode]() {
      int req_num = 0;
      int max_reqs = (mode == 2) ? 2 : 3;
      while (req_num < max_reqs) {
        int cfd = ::accept(srv_fd, nullptr, nullptr);
        if (cfd < 0) break;
        char buf[4096];
        ssize_t n = ::read(cfd, buf, sizeof(buf) - 1);
        std::string req = (n > 0) ? std::string(buf, static_cast<size_t>(n)) : std::string();
        std::string resp;
        if (req_num == 0) {
          if (mode == 2) {
            resp = "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nETag: W/\"weak-v1\"\r\n"
                   "Last-Modified: Wed, 21 Oct 2026 07:28:00 GMT\r\nConnection: close\r\n\r\n" +
                   std::string(500, 'A');
          } else {
            resp = "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nETag: \"strong-v1\"\r\n"
                   "Connection: close\r\n\r\n" + std::string(500, 'A');
          }
        } else if (req_num == 1 && mode == 0) {
          resp = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 500-749/1000\r\n"
                 "Content-Length: 250\r\nConnection: close\r\n\r\n" + std::string(250, 'C');
        } else if (req_num == 1 && mode == 1) {
          resp = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 500-999/1000\r\n"
                 "Content-Length: 0\r\nConnection: close\r\n\r\n";
        } else {
          if (mode == 2 && (req.find("Range:") != std::string::npos || req.find("If-Range:") != std::string::npos)) {
            saw_unexpected_range = true;
          }
          resp = "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nConnection: close\r\n\r\n" +
                 std::string(1000, 'B');
        }
        [[maybe_unused]] ssize_t w = ::write(cfd, resp.data(), resp.size());
        ::close(cfd);
        ++req_num;
      }
      ::close(srv_fd);
    });

    TempDir tmp;
    fs::path dst = tmp.path / "dl.bin";
    HttpClient client(true);
    auto dl = client.download_to_file("http://127.0.0.1:" + std::to_string(port) + "/bin",
                                      dst, 4096, nullptr, kHashSha256);
    srv.join();
    EXPECT(dl.has_value());
    EXPECT(dl->bytes == 1000);
    EXPECT(fs::file_size(dst) == 1000);
  };

  bool unexpected_range = false;
  run_resume_case(0, unexpected_range);
  run_resume_case(1, unexpected_range);
  run_resume_case(2, unexpected_range);
  EXPECT(!unexpected_range);

  {
    TempDir tmp;
    Paths paths = Paths::in_dir(tmp.path);
    EXPECT(paths.ensure_dirs().has_value());
    {
      auto db = Database::open(paths.db_path()).value();
    }
    EXPECT(::chmod(paths.db_path().c_str(), 0644) == 0);
    std::ostringstream oss;
    auto* prev_buf = std::cout.rdbuf(oss.rdbuf());
    bool jmode = false;
    auto rc = run_cli({"--json", "doctor", "--fix"}, paths, jmode);
    std::cout.rdbuf(prev_buf);
    EXPECT(rc.has_value() && jmode);
    std::string out = oss.str();
    EXPECT(out.find("Capsule state database has overly broad permissions") != std::string::npos);
    EXPECT(out.find("\"fixed\":true") != std::string::npos);
    struct stat st{};
    EXPECT(::lstat(paths.db_path().c_str(), &st) == 0 && (st.st_mode & 0077) == 0);
  }
}

TEST_CASE(audit_pass3_resume_etag_and_transient_206) {
  auto run_case = [](int mode) {
    int srv_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    EXPECT(srv_fd >= 0);
    int opt = 1;
    ::setsockopt(srv_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    EXPECT(::bind(srv_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    EXPECT(::listen(srv_fd, 4) == 0);
    socklen_t alen = sizeof(addr);
    EXPECT(::getsockname(srv_fd, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    uint16_t port = ntohs(addr.sin_port);

    bool third_had_range = false;
    std::thread srv([&, mode]() {
      for (int req_num = 0; req_num < 3; ++req_num) {
        int cfd = ::accept(srv_fd, nullptr, nullptr);
        if (cfd < 0) break;
        char buf[4096];
        ssize_t n = ::read(cfd, buf, sizeof(buf) - 1);
        std::string req = (n > 0) ? std::string(buf, static_cast<size_t>(n)) : std::string();
        std::string resp;
        if (req_num == 0) {
          resp = "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nETag: \"v1\"\r\n"
                 "Connection: close\r\n\r\n" + std::string(500, 'A');
        } else if (req_num == 1 && mode == 0) {
          resp = "HTTP/1.1 206 Partial Content\r\nETag: \"v2\"\r\n"
                 "Content-Range: bytes 500-999/1000\r\nContent-Length: 500\r\n"
                 "Connection: close\r\n\r\n" + std::string(500, 'B');
        } else if (req_num == 1 && mode == 1) {
          resp = "HTTP/1.1 206 Partial Content\r\nETag: \"v1\"\r\n"
                 "Content-Range: bytes 500-999/*\r\nContent-Length: 500\r\n"
                 "Connection: close\r\n\r\n" + std::string(500, 'B');
        } else if (req_num == 1 && mode == 2) {
          resp = "HTTP/1.1 206 Partial Content\r\nETag: \"v1\"\r\n"
                 "Content-Range: bytes 500-999/1000\r\nContent-Length: 500\r\n"
                 "Connection: close\r\n\r\n";
        } else {
          if (req.find("Range: bytes=500-") != std::string::npos) third_had_range = true;
          if (mode == 2) {
            resp = "HTTP/1.1 206 Partial Content\r\nETag: \"v1\"\r\n"
                   "Content-Range: bytes 500-999/1000\r\nContent-Length: 500\r\n"
                   "Connection: close\r\n\r\n" + std::string(500, 'B');
          } else {
            resp = "HTTP/1.1 200 OK\r\nETag: \"v2\"\r\nContent-Length: 1000\r\n"
                   "Connection: close\r\n\r\n" + std::string(1000, 'C');
          }
        }
        [[maybe_unused]] ssize_t w = ::write(cfd, resp.data(), resp.size());
        ::close(cfd);
      }
      ::close(srv_fd);
    });

    TempDir tmp;
    fs::path dst = tmp.path / "dl.bin";
    HttpClient client(true);
    auto dl = client.download_to_file("http://127.0.0.1:" + std::to_string(port) + "/bin",
                                      dst, 4096, nullptr, kHashSha256);
    srv.join();
    EXPECT(dl.has_value());
    EXPECT(dl->bytes == 1000);
    std::ifstream in(dst, std::ios::binary);
    std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (mode == 2) {
      EXPECT(third_had_range);
      EXPECT(body == std::string(500, 'A') + std::string(500, 'B'));
    } else {
      EXPECT(!third_had_range);
      EXPECT(body == std::string(1000, 'C'));
      EXPECT(dl->etag == "\"v2\"");
    }
  };

  run_case(0);
  run_case(1);
  run_case(2);
}

TEST_CASE(audit_pass4_config_atomicity_and_deferred_cleanup) {
  TempDir tmp;
  Paths paths = Paths::in_dir(tmp.path);
  EXPECT(paths.ensure_dirs().has_value());
  auto db = Database::open(paths.db_path()).value();

  fs::path af = paths.default_appimages_dir / "AtomApp.AppImage";
  fs::create_directories(paths.default_appimages_dir);
  write_synthetic_elf64(af, {65, 73, 2}, "DWARFS01atom", std::nullopt);
  IntegrateOptions iopts;
  iopts.in_place = true;
  auto rec = integrate_appimage(paths, db, af, iopts).value();

  {
    std::ofstream foreign(rec.desktop_path, std::ios::trunc);
    foreign << "[Desktop Entry]\nType=Application\nName=Foreign\nExec=/bin/true\n";
  }

  bool jmode = false;
  auto cfg_res = run_cli({"config", rec.id, "--autostart", "true", "--wm-class", "CustomWM"}, paths, jmode);
  EXPECT(!cfg_res.has_value());

  auto prof_after = db.get_launch_profile(rec.id).value();
  EXPECT(!prof_after.autostart);
  EXPECT(prof_after.custom_wm_class.empty());
  auto as_path = paths.autostart_file_for(rec.id).value();
  EXPECT(!fs::exists(as_path));
}

} // namespace

int main() {
  std::cout << "Running Capsule C++23 test suite:\n";
  Reg_json_roundtrip_and_depth_limit t1;
  Reg_paths_slugify_and_validation t2;
  Reg_elf_detection_and_upd_info t3;
  Reg_desktop_preserves_localized_and_sanitizes t4;
  Reg_icon_png_and_svg_sanitization t5;
  Reg_squashfs_symlink_escape_blocked t6;
  Reg_ssrf_blocks_private_and_http t7;
  Reg_md4_and_zsync_delta_reuse t8;
  Reg_updater_arch_and_sha256sums t9;
  Reg_sqlite_cli_lifecycle_rollback_trash_and_symlink_safety t10;
  Reg_launch_word_splitting_and_procs t11;
  Reg_repo_input_parser t12;
  Reg_v02_favorites_autostart_icon_cleanup_and_export_import t13;
  Reg_v03_icon_scoring_desktop_actions_and_source_autodetect t14;
  Reg_v03_doctor_repair_and_data_cleanup t15;
  Reg_v04_rename_hide_mtime_sync_and_pango_escape t16;

  Reg_recovery_and_conflicts t17;
  Reg_profile_import_and_actions t18;
  Reg_static_metadata t19;
  Reg_concurrent_initialization_and_versions t20;
  Reg_selective_cleanup_and_autostart_ownership t21;
  Reg_security_hardening_and_batch_queries t22;
  Reg_v054_autodetect_digest_and_url_inference t23;
  Reg_v060_tokens_electron_yml_catalog_pin_sandbox_and_side_by_side t24;
  Reg_v070_hardened_bwrap_rolling_zsync_fts_stats_doctor_and_daemon t25;
  Reg_v080_parser_hardening_verify_history_themes_and_completions t26;
  Reg_v090_sandbox_dns_proc_tracking_stdin_tokens_sig_and_hardening t27;
  Reg_v093_hardening_and_auto_update_verified t28;
  Reg_fast_io_schema_v7_launch_env_idempotent_actions_and_json_parser t29;
  Reg_audit_semver_gitlab_http_elf_zsync_and_zerocopy t30;
  Reg_audit_pass1_security_svg_desktop_bwrap_gitlab_and_cli t31;
  Reg_audit_pass2_svg_resume_and_doctor t32;
  Reg_audit_pass3_resume_etag_and_transient_206 t33;
  Reg_audit_pass4_config_atomicity_and_deferred_cleanup t34;
  std::cout << "\nSummary: " << g_passed << " passed, " << g_failed << " failed.\n";
  return g_failed == 0 ? 0 : 1;
}
