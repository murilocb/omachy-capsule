# Capsule

![Capsule Preview](preview.png)

Fast, hardened **AppImage manager** and **Omarchy 4.x Quickshell plugin** (`io.github.murilocb.capsule`), written in **C++23 + CMake + QML** using native Arch/Linux system libraries.

## Quick Install (Omarchy)

```bash
omarchy plugin add https://github.com/murilocb/omachy-capsule --enable && \
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh --binary-only && \
omarchy bar put io.github.murilocb.capsule --section right
```

> Prefer the UI? Run `omarchy plugin add https://github.com/murilocb/omachy-capsule --enable`, place Capsule on your bar, and click **Build & install CLI** directly inside the panel.

## Highlights

- **Anchored Omarchy Bar Widget & 2-Pane Panel**:
  - Uses Omarchy's native `KeyboardPanel` anchored directly to the Capsule bar icon with live count, urgent update indicator, smooth morphing across neighbouring bar panels, drag-and-drop `.AppImage` inspection, and `en` / `pt-BR` translations.
  - Dedicated **Library** (2-pane Master-Detail with instant search, filter chips for `All`, `Favorites`, `Running`, `Updates`, `No source`, and `Hidden`), **Add** (local file browser, HTTPS URL, or GitHub/GitLab/Codeberg repository), and **Settings** views.
  - Persistent custom display names (`rename`), hide/show from desktop launcher (`NoDisplay=true`), custom & resettable icons, Desktop Actions support, and 1-click CLI installation directly from the panel.
- **Zero-execution, in-process C++23 inspection**:
  - Pure-C++ ELF32/ELF64 parser (`AI\x01`, `AI\x02`, SquashFS, DwarFS, magicless images, `.upd_info`).
  - Native on-demand SquashFS v4.0 reader (`zlib`, `libzstd`, `liblzma`, `liblz4`) — handles 27k+ inode images in milliseconds with automatic `unsquashfs` fallback.
  - DwarFS AppImages supported seamlessly (optional sandboxed `bwrap` + `dwarfsextract`, or clean synthetic `.desktop` fallback).
  - Highest-resolution PNG/SVG icon selection + strict sanitizer (validates IHDR bounds & CRCs, strips ancillary PNG chunks; blocks SVG `<script>`, `<foreignObject>`, `on*=` handlers, XXE `<!ENTITY>`, and external `href`/`url(...)`).
  - Smart update-source auto-detection from `.upd_info`, `X-AppImage-UpdateInformation`, `.desktop` `Homepage`/`URL`, and reverse-DNS IDs (`io.github.*`, `org.codeberg.*`, `com.gitlab.*`).
- **Fast updates, delta downloads & atomic rollback**:
  - Parallel update checks with `libcurl` HTTP/2 + `ETag` / `If-None-Match` (`304 Not Modified`) and persistent notification deduplication (Pango-escaped desktop alerts).
  - Supports GitHub (including monorepo `tag_prefix`, prereleases, native `sha256` digests & `SHA256SUMS`), GitLab, Codeberg/Forgejo, `.zsync`, and static HTTPS.
  - Pure-C++ `.zsync` block-reuse delta downloader over HTTP `Range:` requests (MD4 + OpenSSL `SHA-1` verification).
  - Defense-in-depth SSRF protection (HTTPS-only, blocks loopback/private/link-local/CGNAT IPs on every redirect hop and inside `CURLOPT_OPENSOCKETFUNCTION`) + fail-closed digest policy.
  - Atomic replace with per-app `flock`, PID-verified graceful quit, and 1-click rollback.
- **Native Hyprland & Desktop Lifecycle**:
  - Click focuses the running Hyprland window (`hyprctl`); Shift+Click or *New instance* opens a second window.
  - Automatic FUSE2 fallback (`APPIMAGE_EXTRACT_AND_RUN=1`), HiDPI scaling, Wayland/Ozone hints, GameMode, MangoHud, custom wrappers, autostart at login, and optional Bubblewrap (`bwrap`) sandboxing.
  - Native Linux `inotify` watcher + `mtime`/size change detection on `sync`, `capsule doctor --fix --refresh-icons`, safe `capsule extract`, FreeDesktop Trash removal with optional `--clean-data`, and portable JSON `export`/`import`.

## Dependencies

### Runtime (standard on Omarchy / Arch Linux)
- `sqlite`, `curl`, `openssl`, `zlib`, `zstd`, `xz`, `lz4`
- Optional helpers (auto-detected when installed):
  - `zenity` (or `kdialog` / `qarma`) — native file picker dialogs
  - `squashfs-tools` (`unsquashfs`) — `capsule extract` and SquashFS fallback
  - `bubblewrap` (`bwrap`) — per-app sandboxing
  - `wl-clipboard` (`wl-copy`) — copy CLI / SHA-256 buttons
  - `libnotify` (`notify-send`) — desktop update notifications

### Building from source (used by `install.sh` and 1-click CLI setup)
- `cmake`, `ninja`, `gcc` (C++23), `pkgconf`

## Installation

### Via Omarchy Plugin Manager (Recommended)

```bash
omarchy plugin add https://github.com/murilocb/omachy-capsule.git --enable
omarchy bar put io.github.murilocb.capsule --section right
```

Then either click **Build & install CLI** inside the Capsule panel, or run:

```bash
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh --binary-only
```

`install.sh` compiles the C++23 CLI directly from the reviewed local checkout using CMake + Ninja and installs `~/.local/bin/capsule` atomically (without downloading remote executables). Prebuilt `x86_64` binaries with `SHA256SUMS` are also published on [GitHub Releases](https://github.com/murilocb/omachy-capsule/releases) for optional manual inspection and installation.

### Optional Installer Flags

```bash
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh [OPTIONS]
#   --binary-only     build and install ~/.local/bin/capsule only
#   --dev-link        symlink plugin directory for local development
#   --import-legacy   sync ~/AppImages and import legacy apps.ini update sources
#   --register-mime   register Capsule as default desktop handler for .AppImage files
```

## CLI Quick Reference

```bash
capsule list [--all]                         # List integrated AppImages with live status
capsule status                               # Library, storage, and environment summary
capsule integrate <FILE|URL|owner/repo>      # Integrate local file, URL, or GitHub/GitLab/Codeberg repo
capsule launch <APP> [--new-instance] [--action <ID>]
capsule check [APP] [--notify]               # Parallel ETag update check
capsule update <APP | --all>                 # Download, verify, and atomically update
capsule rollback <APP>                       # Restore previous backup atomically
capsule rename <APP> [NEW_NAME | --reset]    # Set persistent custom display name
capsule hide <APP> / capsule unhide <APP>    # Toggle NoDisplay=true in desktop launcher
capsule set-icon <APP> <IMAGE>               # Install sanitized custom PNG/SVG icon
capsule reset-icon <APP>                     # Restore embedded icon from AppImage
capsule doctor [--fix] [--refresh-icons]     # Verify and repair entries, symlinks, icons, orphans
capsule extract <APP> [--output <DIR>]       # Extract AppImage payload without executing it
capsule inspect-data <APP>                   # List candidate data folders
capsule remove <APP> [--trash|--delete-file] [--data-dir <PATH> ... | --clean-data]
capsule export [--output <FILE>] [--omit-env]
capsule import <FILE> [--dry-run] [--merge] [--include-launch] [--install] [--allow-unverified]
```

### Upgrading to 0.5.x

When you update Capsule through the Omarchy plugin manager, an already-installed CLI is rebuilt automatically in `~/.cache/capsule/build` from the updated plugin checkout while keeping your library accessible. If build tools are missing, the panel keeps your library usable and shows a **Rebuild CLI** button. Run `capsule check` to refresh cached release information. Use `capsule doctor` to inspect legacy shortcuts and duplicate paths. After reviewing the report, `capsule doctor --fix` can migrate managed launchers to `capsule-<id>.desktop`. To unregister a duplicate without deleting the executable, use `capsule remove <ID>` without file or data flags.

- **Updates.** Bulk updates skip hidden apps and versions that cannot be ordered numerically. Review those versions individually. Direct HTTPS downloads have no trusted checksum and require `--allow-unverified`. Use this only for a source you trust.
- **Removal.** Repeat `--data-dir` for each path selected from `inspect-data`. The broader `--clean-data` moves all matching folders to the trash. Name matches can include another application's files.
- **Exports.** File exports use mode `0600`. The panel omits environment variables by default. Use `--omit-env` for the same behavior in the CLI. Arguments and URLs may still contain sensitive values.
- **Imports.** Preview with `capsule import library.json --dry-run`. To apply only the reviewed file, pass `--expect-sha256 <sha256>` using the preview digest. Explicit null names and sources reset local values unless you use `--merge`. Missing apps are skipped unless you pass `--install`. Launch profiles, including login commands and environment variables, require `--include-launch`. An imported file alone cannot authorize unverified downloads. The same opt-in flags apply to legacy imports with `capsule sync --import-legacy`.
- **Launch profiles.** Choose either a custom wrapper or Bubblewrap. For environment values with spaces, commas or quotes, use a JSON object such as `{"TITLE":"Demo App","LIST":"en,pt"}` in the editor.

### Bar and library

The bar displays the installed count, including hidden apps. A second number shows available updates for visible apps. The counter uses `capsule --json status --brief` at startup and keeps its last valid value during retries. The panel gets app details and storage information together from `capsule --json list --all --summary`.

Use **Ctrl+F** to focus search, **Page Up** or **Page Down** to move through the list, and **Esc** to clear search or return to the library. The download button beside the star updates that app. Hover over a shortened title to see the full name.

## Build & Test

```bash
# Release build (LTO + stripped)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Debug + AddressSanitizer & UndefinedBehaviorSanitizer tests
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCAPSULE_ENABLE_SANITIZERS=ON
cmake --build build-asan
ctest --test-dir build-asan --output-on-failure
# Node.js enables the store tests. On Omarchy, qs and jq enable an isolated bar test.
```

## Removal

Review `capsule list --all` and unregister each app with `capsule remove <ID>` to remove its managed shortcuts while keeping its executable. Removing the state directory below deletes the library database and rollback backups.

```bash
omarchy plugin remove io.github.murilocb.capsule
rm -f ~/.local/bin/capsule
rm -rf ~/.local/state/capsule ~/.config/capsule
update-desktop-database ~/.local/share/applications 2>/dev/null || true
```

## License

MIT — Murilo Colussi
