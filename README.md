# Capsule

Fast, hardened **AppImage manager** and **Omarchy 4.x Quickshell plugin**, written in **C++23 + CMake + QML** using native Arch/Linux system libraries (`libcurl`, `sqlite3`, `openssl`, `zlib`, `libzstd`, `liblzma`, `liblz4`).

## Highlights

- **Zero-execution, in-process C++23 inspection**:
  - Pure-C++ ELF32/ELF64 parser (`AI\x01`, `AI\x02`, SquashFS, DwarFS, magicless images, `.upd_info`).
  - Native on-demand SquashFS v4.0 reader using system `zlib`, `libzstd`, `liblzma`, and `liblz4` — decompresses only the metadata blocks needed for `.desktop` and icons (`O(depth)`, no 20k-inode limit, handles 27k+ inode images like `mkw-recomp` in milliseconds), with automatic `unsquashfs` fallback for quirky images.
  - DwarFS AppImages supported seamlessly: optional sandboxed `bwrap` + `dwarfsextract` when installed, or clean synthetic `.desktop` fallback.
  - Strict PNG/SVG icon sanitizer (validates IHDR bounds & CRCs, strips ancillary chunks; blocks SVG `<script>`, `<foreignObject>`, `on*=` handlers, XXE `<!ENTITY>`, and external `href`/`url(...)`).
- **SQLite state & zero notification spam**:
  - Single WAL-mode database (`~/.local/state/capsule/state.db`) holding apps, update sources, launch profiles, and settings.
  - Persistent `notified_version` deduplication guarantees each available version notifies once and never loops.
- **Fast parallel updates, ETag caching, pure-C++ `.zsync` delta & instant rollback**:
  - Concurrent update checks (`std::jthread` pool) using `libcurl` HTTP/2 + `ETag` / `If-None-Match` (`304 Not Modified`).
  - Providers: GitHub (with monorepo `tag_prefix`, prereleases, native `sha256` digest & `SHA256SUMS` fallback), GitLab, Codeberg/Forgejo, `.zsync`, and static HTTPS.
  - Pure-C++ `.zsync` block-reuse delta downloader over HTTP `Range:` requests (RFC 1320 MD4 + OpenSSL `SHA-1` verification, automatic full-download fallback).
  - Defense-in-depth SSRF guard (HTTPS-only, blocks loopback/private/link-local/CGNAT IPs on every redirect hop AND inside `CURLOPT_OPENSOCKETFUNCTION` against DNS rebinding) + fail-closed digest policy.
  - Atomic replace with per-app `flock`, PID-verified graceful quit, and 1-click rollback from saved previous version backup.
- **Native Hyprland & Linux Desktop integration**:
  - Clicking a running app focuses its existing Hyprland window (`hyprctl`); Shift+Click opens a new instance.
  - Auto-detects missing FUSE2 (`APPIMAGE_EXTRACT_AND_RUN=1`), auto-scales HiDPI (`GDK_SCALE`), Wayland/Ozone hints, GameMode, MangoHud, and optional Bubblewrap (`bwrap`) sandboxing.
  - Native Linux `inotify` folder watcher (`capsule sync --watch`) and FreeDesktop Trash removal.
- **Omarchy 4.x Quickshell Plugin (`io.github.murilocb.capsule`)**:
  - `BarWidget.qml` (live count, urgent update badge, drag-and-drop `.AppImage` preview).
  - `Service.qml` (owns all downloads, updates, checks, 1-click CLI builds, and `inotify` watcher so closing `Panel.qml` never interrupts anything).
  - `Panel.qml` (theme-aware `qs.Ui`, `en` & `pt-BR` i18n, instant filter, native file picker, install straight from GitHub/GitLab/Codeberg repo URLs, Global Settings + backup cleanup + JSON export/import drawer, live NDJSON progress bars, favorites, Open Folder, custom icons, autostart at login, custom wrappers, and env var editor).

## Build & Test

```bash
# Release build (LTO + stripped)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Debug + AddressSanitizer & UndefinedBehaviorSanitizer tests
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCAPSULE_ENABLE_SANITIZERS=ON
cmake --build build-asan
ctest --test-dir build-asan --output-on-failure
```

## Installation

### Option 1 — Via `omarchy plugin add`

```bash
omarchy plugin add https://github.com/murilocb/omachy-capsule.git --enable
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh --import-legacy --register-mime
```

### Option 2 — From a local clone

```bash
git clone https://github.com/murilocb/omachy-capsule.git
cd omachy-capsule
./install.sh
# Optional flags:
#   --dev-link        symlink plugin for development
#   --import-legacy   import ~/AppImages + update sources from io.github.glasschan.appimage/apps.ini
#   --register-mime   register Capsule as default .AppImage MIME handler
```

## License

MIT — Murilo Colussi
