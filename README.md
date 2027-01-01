# Capsule

![Capsule Preview](preview.png)

Fast, hardened **AppImage manager plugin for Omarchy 4.x** (`io.github.murilocb.capsule`), written in **C++23 + CMake + QML** using native Arch/Linux system libraries.

## Quick Install (Omarchy)

```bash
omarchy plugin add https://github.com/murilocb/omachy-capsule --enable && \
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh --binary-only && \
omarchy bar put io.github.murilocb.capsule --section right
```

> Prefer the UI? Run `omarchy plugin add https://github.com/murilocb/omachy-capsule --enable`, place Capsule on your bar, and click **Build & install helper** directly inside the panel.

## Highlights

- **Anchored Omarchy Bar Widget & 2-Pane Panel**:
  - Uses Omarchy's native `KeyboardPanel` anchored directly to the Capsule bar icon with live count, urgent update indicator, smooth morphing across neighbouring bar panels, drag-and-drop `.AppImage` inspection, and `en` / `pt-BR` translations.
  - Dedicated **Library** (2-pane Master-Detail with instant search, keyboard shortcuts `Ctrl+U` / `Ctrl+Shift+U` / `Ctrl+E` / `Ctrl+S`, sort modes for `Name`, `Recent`, `Most used`, `Size`, `Updated`, filter chips for `All`, `Favorites`, `Running`, `Updates`, `Errors`, and `Hidden`, persistent error diagnostics with 1-click retry/edit, and a collapsible **Advanced options** drawer in Configure), **Discover** (full-height AppImageHub browser across 5,000+ deduplicated apps with instant SQLite FTS5 search, quality-ranked category browsing with pagination, keyboard navigation, installed badges with jump-to-library, and 1-click verified install with live progress), **Add** (local file browser, drag-and-drop, ephemeral **Try in sandbox**, HTTPS URL, or GitHub/GitLab/Codeberg repository), and **Settings** (native folder picker, optional auto-update for idle verified apps, masked GitHub token sent over stdin, SHA-256 & signature verification, maintenance, and export/import).
  - Visual release notes and **Versions & downgrade picker**, live download speed (MB/s), ETA, and **Cancel** button, persistent custom display names, hide/show (`NoDisplay=true`), custom & resettable icons, Desktop Actions, and 1-click helper setup.
- **Zero-execution, hardened C++23 inspection**:
  - Pure-C++ ELF32/ELF64 parser (`AI\x01`, `AI\x02`, SquashFS, DwarFS, magicless images, `.upd_info`, embedded `.sha256_sig`/`.sig_key` detection).
  - Hardened in-process SquashFS v4.0 reader (`zlib`, `libzstd`, `liblzma`, `liblz4`) with overflow/cap guards and `bwrap`-sandboxed `unsquashfs`/`dwarfsextract` fallback.
  - Highest-resolution PNG/SVG icon selection + strict sanitizer (validates IHDR bounds & CRCs, strips ancillary PNG chunks; blocks SVG `<script>`, `<foreignObject>`, `<animate>`, `<feImage>`, `on*=` handlers, XML entities, CSS escapes, XXE `<!ENTITY>`, and external `href`/`url(...)`).
  - Smart update-source auto-detection from `.upd_info`, Electron `resources/app-update.yml` (with active `latest-linux.yml` probing), FreeDesktop AppStream metainfo XML, `.desktop` metadata, reverse-DNS IDs, and direct HTTPS download URLs.
  - Release binaries compiled with PIE, Full RELRO (`-Wl,-z,relro,-z,now`), `-Wl,-z,noexecstack`, `-fstack-protector-strong`, `-fstack-clash-protection`, `-D_FORTIFY_SOURCE=3`, and `-D_GLIBCXX_ASSERTIONS`.
- **Fast updates, rolling delta downloads & verification**:
  - Parallel update checks with persistent `libcurl` HTTP/2 handles, TLS 1.2+ minimum, single-lookup DNS pinning (`CURLOPT_RESOLVE`) + `CURLOPT_OPENSOCKETFUNCTION` anti-SSRF, `ETag` / `If-None-Match` (`304 Not Modified`), exponential-backoff retries, `Range`/`If-Range` download resume, free disk-space preflight, and clean cancellation.
  - Supports GitHub (monorepo pagination, tag prefix, prereleases, native `sha256` digests & `SHA256SUMS`), GitLab (including self-hosted), Codeberg/Forgejo, `electron-yml` (`latest-linux.yml` + SHA-512), `.zsync`, and static HTTPS — plus version pinning, release listing, and targeted version switch/downgrade.
  - Pure-C++ `.zsync` byte-by-byte rolling checksum delta downloader (64 KiB bloom filter + zero-copy MD4 + dual `zsync+sha256` cross-check when upstream provides SHA-256).
  - Local API token store (`~/.config/capsule/tokens.json`, mode `0600`, never exported or echoed) to raise GitHub API limits to 5,000 req/h.
  - Atomic replace with per-app `flock`, PID-verified graceful quit, 1-click rollback, private `0700`/`0600` state & SQLite permissions, and on-disk integrity & signature verification (SHA-256 + cryptographic OpenPGP verification of embedded Type 2 `.sha256_sig`/`.sig_key` and companion `.asc`/`.sig` signatures).
- **Native Hyprland & Hardened Bubblewrap Lifecycle**:
  - Direct Hyprland UNIX socket IPC (<1 ms focus/monitor scale without spawning `hyprctl`), custom `StartupWMClass` overrides, launch usage tracking, and process tracking across sandboxed and nested launches.
  - Hardened Bubblewrap (`bwrap`) sandbox: `--unshare-pid/ipc/uts/cgroup`, `--new-session`, `--cap-drop ALL`, `--clearenv` allowlist, symlink-aware `/etc/resolv.conf` DNS binding (`systemd-resolved` / NetworkManager), NVIDIA + `/dev/dri` GPU pass-through in strict device mode, isolated `--tmpfs $XDG_RUNTIME_DIR` (binding only Wayland, PipeWire, PulseAudio, and filtered `xdg-dbus-proxy` portal bus — never exposing Hyprland, raw D-Bus, SSH, or GPG sockets), prefix-guarded extra paths, read-only user fonts/icons/themes, in-sandbox GameMode & MangoHud support, and per-app network toggle.
  - Portable home mode (isolating `HOME` and all `XDG_*_HOME` dirs inside `.home`/`.config`), autostart with delay, automatic FUSE2 fallback, HiDPI scaling, Wayland/Ozone hints, GameMode, MangoHud, custom wrappers, parallel `inotify` folder sync, library check & repair (including SQLite integrity & permission checks), FreeDesktop Trash cleanup, and portable JSON backup export/import.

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

The bar displays the installed count (including hidden apps) and available updates for visible apps. Inside the panel:
- `Ctrl+F` focuses Library search, `Ctrl+N` opens Add, `Ctrl+,` opens Settings, `Ctrl+1/2/3/4` switches views (Library, Discover, Add, Settings)
- `Ctrl+R` checks for updates, `Ctrl+U` updates the selected app, `Ctrl+Shift+U` updates all eligible apps, `Ctrl+E` toggles the Config editor (`Ctrl+S` saves while editing)
- `Up/Down`, `PageUp/PageDown` navigate Library and Discover lists, `Enter` launches/focuses (`Shift+Enter` opens a new instance) or installs/opens in Discover, and `Esc` clears search/filters or returns to the library.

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
omarchy plugin remove io.github.murilocb.capsule
rm -f ~/.local/bin/capsule
rm -rf ~/.local/state/capsule ~/.config/capsule
update-desktop-database ~/.local/share/applications 2>/dev/null || true
```

## License

MIT — Murilo Colussi
