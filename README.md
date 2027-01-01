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
  - Dedicated **Library** (2-pane Master-Detail with instant search, keyboard shortcuts `Ctrl+U` / `Ctrl+Shift+U` / `Ctrl+E` / `Ctrl+S`, sort modes for `Name`, `Recent`, `Most used`, `Size`, `Updated`, clean filter chips for `All`, `Favorites`, `Running`, `Updates`, `Errors`, and `Hidden`, persistent error diagnostics with 1-click retry/edit, and a collapsible **Advanced options** drawer in Configure), **Discover** (dedicated full-height AppImageHub browser across 5,000+ deduplicated apps with instant SQLite FTS5 search, quality-ranked category browsing with pagination, keyboard navigation, installed badges with jump-to-library, and 1-click verified install with live progress), **Add** (local file browser, drag-and-drop, ephemeral **Try in sandbox**, HTTPS URL, or GitHub/GitLab/Codeberg repository), and **Settings** (native folder picker, optional auto-update for idle verified apps, masked GitHub token sent over stdin, SHA-256 & signature verification, maintenance, and export/import).
  - Visual release notes and **Versions & downgrade picker**, live download speed (MB/s), ETA, and **Cancel** button, persistent custom display names (`rename`), hide/show (`NoDisplay=true`), custom & resettable icons, Desktop Actions, and 1-click CLI setup.
- **Zero-execution, hardened C++23 inspection**:
  - Pure-C++ ELF32/ELF64 parser (`AI\x01`, `AI\x02`, SquashFS, DwarFS, magicless images, `.upd_info`, embedded `.sha256_sig`/`.sig_key` detection).
  - Hardened in-process SquashFS v4.0 reader (`zlib`, `libzstd`, `liblzma`, `liblz4`) with overflow/cap guards and `bwrap`-sandboxed `unsquashfs`/`dwarfsextract` extraction and fallback.
  - Highest-resolution PNG/SVG icon selection + strict sanitizer (validates IHDR bounds & CRCs, strips ancillary PNG chunks; blocks SVG `<script>`, `<foreignObject>`, `<animate>`, `<feImage>`, `on*=` handlers, XML entities, CSS escapes, XXE `<!ENTITY>`, and external `href`/`url(...)`).
  - Smart update-source auto-detection (`capsule source --detect`) from `.upd_info`, Electron `resources/app-update.yml` (with active `latest-linux.yml` probing), FreeDesktop AppStream metainfo XML, `.desktop` metadata, reverse-DNS IDs, and direct HTTPS download URLs.
  - Release binaries compiled with PIE, Full RELRO (`-Wl,-z,relro,-z,now`), `-Wl,-z,noexecstack`, `-fstack-protector-strong`, `-fstack-clash-protection`, `-D_FORTIFY_SOURCE=3`, and `-D_GLIBCXX_ASSERTIONS`.
- **Fast updates, rolling delta downloads & verification**:
  - Parallel update checks with persistent `libcurl` HTTP/2 handles, TLS 1.2+ minimum, single-lookup DNS pinning (`CURLOPT_RESOLVE`) + `CURLOPT_OPENSOCKETFUNCTION` anti-SSRF, `ETag` / `If-None-Match` (`304 Not Modified`), exponential-backoff retries, `Range`/`If-Range` download resume, free disk-space preflight, and clean `SIGINT`/`SIGTERM` cancellation.
  - Supports GitHub (monorepo pagination, `tag_prefix`, prereleases, native `sha256` digests & `SHA256SUMS`), GitLab (including self-hosted `--url`), Codeberg/Forgejo, `electron-yml` (`latest-linux.yml` + SHA-512), `.zsync`, and static HTTPS — plus version pinning (`--pin`), release listing (`versions`), targeted version switch (`update --version`), and `update_history` audit logging.
  - Pure-C++ `.zsync` byte-by-byte rolling checksum delta downloader (64 KiB bloom filter + zero-copy MD4 + dual `zsync+sha256` cross-check when upstream provides SHA-256).
  - Local API token store (`~/.config/capsule/tokens.json`, mode `0600`, accepted via `--tokens-stdin` / `--github-token-stdin` so secrets never appear in `argv`, never exported or echoed) to raise GitHub API limits to 5,000 req/h.
  - Atomic replace with per-app `flock`, PID-verified graceful quit, 1-click rollback, private `0700`/`0600` state & SQLite permissions, and on-disk `capsule verify` (SHA-256 + cryptographic OpenPGP verification of embedded Type 2 `.sha256_sig`/`.sig_key` and companion `.asc`/`.sig` signatures).
- **Native Hyprland & Hardened Bubblewrap Lifecycle**:
  - Direct Hyprland UNIX socket IPC (<1 ms focus/monitor scale without spawning `hyprctl`), custom `StartupWMClass` overrides, launch usage tracking (`last_launched_at`, `launch_count`), and `CAPSULE_APP_PATH`/`CAPSULE_APP_ID` process tracking across sandboxed and nested launches.
  - Hardened Bubblewrap (`bwrap`) sandbox: `--unshare-pid/ipc/uts/cgroup`, `--new-session`, `--cap-drop ALL`, `--clearenv` allowlist, symlink-aware `/etc/resolv.conf` DNS binding (`systemd-resolved` / NetworkManager), NVIDIA + `/dev/dri` GPU pass-through in `--sandbox-strict-dev`, isolated `--tmpfs $XDG_RUNTIME_DIR` (binding only Wayland, PipeWire, PulseAudio, and filtered `xdg-dbus-proxy` portal bus — never exposing Hyprland, raw D-Bus, SSH, or GPG sockets), prefix-guarded `--sandbox-paths`, read-only user fonts/icons/themes, in-sandbox GameMode & MangoHud support, and per-app `--sandbox-net`.
  - Complete portable home mode (`--portable-home` isolating `HOME` and all `XDG_*_HOME` dirs inside `.home`/`.config`), autostart with delay (`--autostart-delay`), automatic FUSE2 fallback, HiDPI scaling, Wayland/Ozone hints, GameMode, MangoHud, custom wrappers, parallel `inotify` sync, `capsule doctor --fix --refresh-icons` (including SQLite integrity & permission checks), `capsule daemon` (`systemd --user` timer/watcher), `capsule extract`, FreeDesktop Trash cleanup, shell completions, and portable JSON `export`/`import`.

## Dependencies

### Runtime (standard on Omarchy / Arch Linux)
- `sqlite`, `curl`, `openssl`, `zlib`, `zstd`, `xz`, `lz4`
- Optional helpers (auto-detected when installed):
  - `bubblewrap` (`bwrap`) & `xdg-dbus-proxy` — hardened per-app sandboxing with portal D-Bus filtering
  - `zenity` (or `kdialog` / `qarma`) — native file picker dialogs
  - `squashfs-tools` (`unsquashfs`) & `dwarfs` (`dwarfsextract`) — `capsule extract` and payload fallbacks
  - `gnupg` (`gpg`) — optional companion `.asc`/`.sig` verification in `capsule verify`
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

`install.sh` compiles the C++23 CLI directly from the reviewed local checkout using CMake + Ninja and installs `~/.local/bin/capsule` atomically (without downloading remote executables). Prebuilt `x86_64` and `aarch64` binaries plus `capsule-plugin.tar.gz` and `SHA256SUMS` are also published on [GitHub Releases](https://github.com/murilocb/omachy-capsule/releases) for optional manual inspection and installation.

### Optional Installer Flags

```bash
~/.config/omarchy/plugins/io.github.murilocb.capsule/install.sh [OPTIONS]
#   --binary-only     build and install ~/.local/bin/capsule only
#   --dev-link        symlink plugin directory for local development
#   --import-legacy   sync ~/AppImages and import legacy apps.ini update sources
#   --register-mime   register Capsule as default desktop handler for .AppImage files
#   --completions     install shell completions for bash, zsh, and fish
#   --uninstall       remove CLI, plugin, daemon units, completions, and MIME handler
```

## CLI Quick Reference

```bash
capsule list [--all]                         # List integrated AppImages with live status
capsule status                               # Library, storage, and environment summary
capsule search [QUERY] [--category NAME] [--limit N]
                                             # Instant SQLite FTS5 search over AppImageHub (5,500+ apps)
capsule run <FILE> [--sandbox] [--no-net]    # Try a local AppImage once without integrating
capsule integrate <FILE|URL|owner/repo> [--side-by-side]
capsule launch <APP> [--new-instance] [--action <ID>] [--delay <SECS>]
capsule check [APP] [--notify]               # Parallel HTTP/2 + ETag update check
capsule versions <APP> [--limit N]           # List recent upstream releases
capsule update <APP | --all> [--version TAG] # Download, verify, and atomically update or downgrade
capsule rollback <APP>                       # Restore previous backup atomically
capsule verify [APP | --all]                 # Verify on-disk SHA-256 and embedded/GPG signatures
capsule history [APP] [--limit N]            # Show update history and zsync delta savings
capsule source <APP> [--detect | --pin true|false | --kind ... ]
capsule config <APP> [--sandbox true --sandbox-net false --sandbox-strict-dev true --sandbox-paths ~/Downloads:ro]
capsule config <APP> [--portable-home true | --wm-class <CLASS> | --autostart-delay <SECS>]
capsule settings [--tokens-stdin | --github-token-stdin | --gitlab-token-stdin]
capsule daemon [status|install|uninstall] [--watch]
capsule completions <bash|zsh|fish>          # Print shell completion script
capsule rename <APP> [NEW_NAME | --reset]    # Set persistent custom display name
capsule hide <APP> / capsule unhide <APP>    # Toggle NoDisplay=true in desktop launcher
capsule set-icon <APP> <IMAGE>               # Install sanitized custom PNG/SVG icon
capsule reset-icon <APP>                     # Restore embedded icon from AppImage
capsule doctor [--fix] [--refresh-icons]     # Verify and repair entries, symlinks, icons, orphans
capsule extract <APP> [--output <DIR>]       # Extract AppImage payload without executing it
capsule inspect-data <APP>                   # List candidate data/sandbox/portable folders
capsule remove <APP> [--trash|--delete-file] [--data-dir <PATH> ... | --clean-data]
capsule export [--output <FILE>] [--omit-env]
capsule import <FILE> [--dry-run] [--merge] [--include-launch] [--install] [--allow-unverified]
```

### Shell Completions

```bash
# Bash
eval "$(capsule completions bash)"

# Zsh
eval "$(capsule completions zsh)"

# Fish
capsule completions fish | source
```

### Upgrading & Security Notes

When you update Capsule through the Omarchy plugin manager, an already-installed CLI is rebuilt automatically in `~/.cache/capsule/build` from the updated plugin checkout while keeping your library accessible. Run `capsule check` to refresh cached release information and `capsule doctor` to inspect legacy shortcuts, orphaned temp/sandbox files, or missing runtime tools.

- **Updates & Tokens.** Bulk updates skip hidden, pinned, and non-numeric version diffs. Direct HTTPS downloads have no trusted checksum and require `--allow-unverified`. API tokens saved via `capsule settings --github-token` (or the Settings panel) are stored only in `~/.config/capsule/tokens.json` (`0600`) and are never included in exports or JSON responses.
- **Removal.** Repeat `--data-dir` for each path selected from `inspect-data`. The broader `--clean-data` moves all matching folders (including sandbox and `.home`/`.config` portable folders) to the trash.
- **Exports & Imports.** Exports use mode `0600` and omit environment variables by default in the panel (`--omit-env` in CLI). Preview imports with `capsule import library.json --dry-run` and pass `--expect-sha256 <sha256>` to apply the reviewed file. Launch profiles require explicit `--include-launch`.
- **Sandboxing & Portable Mode.** Bubblewrap (`--sandbox`), custom wrappers (`--wrapper`), and portable home (`--portable-home`) are mutually exclusive. For environment values with spaces, commas or quotes, use a JSON object such as `{"TITLE":"Demo App","LIST":"en,pt"}` in the editor.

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

Review `capsule list --all` and unregister each app with `capsule remove <ID>` to remove its managed shortcuts while keeping its executable. Removing the state directory below deletes the library database and rollback backups.

```bash
omarchy plugin remove io.github.murilocb.capsule
rm -f ~/.local/bin/capsule
rm -rf ~/.local/state/capsule ~/.config/capsule
update-desktop-database ~/.local/share/applications 2>/dev/null || true
```

## License

MIT — Murilo Colussi
