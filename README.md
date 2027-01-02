# Capsule

![Capsule Preview](preview.png)

Fast, hardened **AppImage manager plugin for Omarchy 4.x** (`io.github.murilocb.capsule`), written in **C++23 + CMake + QML** using native Arch/Linux system libraries.

## Quick Install (Omarchy)

```bash
omarchy plugin add https://github.com/murilocb/omachy-capsule.git --enable && \
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh --binary-only && \
omarchy bar put io.github.murilocb.capsule --section right
```

> Prefer the UI? Run `omarchy plugin add https://github.com/murilocb/omachy-capsule.git --enable`, place Capsule on your bar, and click **Build & install helper** directly inside the panel.

## Highlights

- **Native Omarchy Bar Widget & 2-Pane Panel**:
  - Anchored directly to the Capsule bar icon via Omarchy's `KeyboardPanel` with live app count, urgent update indicator, middle-click update check, drag-and-drop `.AppImage` inspection, and `en` / `pt-BR` translations.
  - **Library**: 2-pane master-detail view with instant search, double-click to open/focus, sort modes (`Name`, `Recent`, `Most used`, `Size`, `Updated`), filter chips (`All`, `Favorites`, `Running`, `Updates`, `Errors`, `Hidden`), release notes, versions & downgrade picker, custom display names, custom/resettable icons, Desktop Actions, and collapsible **Advanced options**.
  - **Discover**: AppImageHub browser across 5,000+ deduplicated apps with instant SQLite FTS5 search, category browsing with pagination, sanitized locally cached app icons, installed badges with jump-to-library, and 1-click verified install with live progress and cancellation.
  - **Add & Settings**: Local file picker, drag-and-drop, ephemeral **Try in sandbox**, HTTPS URL or GitHub/GitLab/Codeberg/Forgejo install, optional auto-update for idle verified apps, masked GitHub token (stored `0600`), SHA-256 & OpenPGP signature verification, library check & repair, and portable JSON backup export/import.
- **Zero-Execution C++23 Inspection & Hardening**:
  - Pure-C++ ELF32/ELF64 parser (`AI\x01`, `AI\x02`, SquashFS, DwarFS, magicless images, `.upd_info`, embedded `.sha256_sig`/`.sig_key`) and in-process SquashFS v4.0 reader (`zlib`, `zstd`, `xz`, `lz4`) with `bwrap`-sandboxed `unsquashfs`/`dwarfsextract` fallback.
  - Highest-resolution PNG/SVG icon extraction + strict sanitizer (IHDR/CRC validation, ancillary PNG chunk stripping, SVG active content / XXE / external ref blocking).
  - Smart update-source auto-detection from `.upd_info`, Electron `resources/app-update.yml` (with active `latest-linux.yml` probing), FreeDesktop AppStream metainfo XML, `.desktop` metadata, reverse-DNS IDs, and direct download URLs.
  - Release binaries compiled with PIE, Full RELRO (`-Wl,-z,relro,-z,now`), `-Wl,-z,noexecstack`, `-fstack-protector-strong`, `-fstack-clash-protection`, `-D_FORTIFY_SOURCE=3`, and `-D_GLIBCXX_ASSERTIONS`.
- **Fast Updates, Delta Downloads & Verification**:
  - Parallel update checks with persistent `libcurl` HTTP/2 handles, TLS 1.2+ minimum, DNS pinning + `CURLOPT_OPENSOCKETFUNCTION` anti-SSRF, `ETag` / `304 Not Modified`, exponential-backoff retries, `Range`/`If-Range` download resume, and free disk-space preflight.
  - Supports GitHub (monorepo pagination, tag prefix, prereleases, native `sha256` digests & `SHA256SUMS`), GitLab (including self-hosted), Codeberg/Forgejo, `electron-yml` (`latest-linux.yml` + SHA-512), `.zsync`, and static HTTPS — plus version pinning and targeted version switching.
  - Pure-C++ `.zsync` rolling checksum delta downloader (64 KiB bloom filter + zero-copy MD4 + dual `zsync+sha256` verification) and zero-copy atomic promotion on replace with per-app `flock`, PID-verified graceful quit, 1-click rollback, and on-disk SHA-256 + OpenPGP verification.
- **Native Hyprland & Hardened Bubblewrap Lifecycle**:
  - Direct Hyprland UNIX socket IPC (<1 ms focus and monitor scale detection), custom `StartupWMClass`, launch usage tracking, and process tracking across sandboxed and nested launches.
  - Hardened Bubblewrap (`bwrap`) sandbox: namespace isolation, `--cap-drop ALL`, `--clearenv` allowlist, symlink-aware `/etc/resolv.conf` DNS binding, NVIDIA + `/dev/dri` GPU pass-through in strict device mode, isolated `$XDG_RUNTIME_DIR` with filtered `xdg-dbus-proxy` portal bus, prefix-guarded extra paths, read-only user fonts/icons/themes, in-sandbox GameMode & MangoHud, and per-app network toggle.
  - Portable home mode (`.home`/`.config`), autostart with delay, automatic FUSE2 fallback, HiDPI scaling, Wayland/Ozone hints, GameMode, MangoHud, custom wrappers, parallel `inotify` folder sync, and FreeDesktop Trash cleanup.

## Dependencies

### Runtime (standard on Omarchy / Arch Linux)
- `sqlite`, `curl`, `openssl`, `zlib`, `zstd`, `xz`, `lz4`
- Optional helpers (auto-detected when installed):
  - `bubblewrap` (`bwrap`) & `xdg-dbus-proxy` — hardened per-app sandboxing with portal D-Bus filtering
  - `zenity` (or `kdialog` / `qarma`) — native file picker dialogs
  - `squashfs-tools` (`unsquashfs`) & `dwarfs` (`dwarfsextract`) — payload extraction fallbacks
  - `gnupg` (`gpg`) — optional embedded/companion `.asc`/`.sig` signature verification
  - `libnotify` (`notify-send`) — desktop update notifications

### Building from source (used by `install.sh` and 1-click plugin setup)
- `cmake`, `ninja`, `gcc` (C++23), `pkgconf`

## Installation

### Via Omarchy Plugin Manager (Recommended)

```bash
omarchy plugin add https://github.com/murilocb/omachy-capsule.git --enable
omarchy bar put io.github.murilocb.capsule --section right
```

Then either click **Build & install helper** inside the Capsule panel, or run:

```bash
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh --binary-only
```

`install.sh` compiles the C++23 backend helper directly from the local checkout using CMake + Ninja and installs `~/.local/bin/capsule` atomically (without downloading remote executables). Prebuilt `x86_64` and `aarch64` binaries plus `capsule-plugin.tar.gz` and `SHA256SUMS` are also published on [GitHub Releases](https://github.com/murilocb/omachy-capsule/releases) for optional manual inspection and installation.

### Installer Options

```bash
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh [OPTIONS]
#   --binary-only     build and install ~/.local/bin/capsule only
#   --dev-link        symlink plugin directory for local development
#   --uninstall       remove Capsule backend helper and plugin
```

### Upgrading & Security Notes

When you update Capsule through the Omarchy plugin manager, an already-installed helper is rebuilt automatically in `~/.cache/capsule/build` from the updated plugin checkout while keeping your library accessible.

- **Updates & Tokens.** Bulk updates skip hidden, pinned, and non-numeric version diffs. Direct HTTPS downloads have no trusted checksum and require explicit opt-in. GitHub API tokens saved in Settings are stored only in `~/.config/capsule/tokens.json` (`0600`) and are never included in exports or JSON responses.
- **Removal.** **Trash app** moves the AppImage binary to the FreeDesktop trash and unregisters its desktop entry; **Trash + data** opens a review screen so you can pick which sandbox, portable, or XDG folders to trash.
- **Exports & Imports.** Exports use mode `0600` and omit environment variables by default. Imports open a review screen before applying; restoring launch profiles requires explicit opt-in.
- **Sandboxing & Portable Mode.** Bubblewrap sandbox, custom wrappers, and portable home are mutually exclusive. For environment values with spaces, commas, or quotes, use a JSON object such as `{"TITLE":"Demo App","LIST":"en,pt"}` in the editor.

### Bar, Panel & Keyboard Shortcuts

The bar displays the installed count (including hidden apps) and available updates for visible apps. **Middle-click** the bar icon to check for updates immediately. Inside the panel:
- `Ctrl+F` focuses Library search, `Ctrl+N` opens Add, `Ctrl+,` opens Settings, `Ctrl+1/2/3/4` switches views (Library, Discover, Add, Settings)
- `Ctrl+R` checks for updates, `Ctrl+U` updates the selected app, `Ctrl+Shift+U` updates all eligible apps, `Ctrl+E` toggles the Config editor (`Ctrl+S` saves while editing)
- `Up/Down`, `PageUp/PageDown` navigate Library and Discover lists (even after clicking a row or filter), `Enter` (or **double-click**) launches/focuses (`Shift+Enter` opens a new instance) or installs/opens in Discover, and `Esc` clears search/filters or returns to the library.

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

```bash
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh --uninstall
# or: omarchy plugin remove io.github.murilocb.capsule && rm -f ~/.local/bin/capsule
rm -rf ~/.local/state/capsule ~/.config/capsule ~/.cache/capsule
update-desktop-database ~/.local/share/applications 2>/dev/null || true
```

## License

MIT — Murilo Colussi
