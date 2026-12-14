#!/usr/bin/env bash
# Exercise real Quickshell widget/service startup without touching the live bar or library.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
export HOME="$work/home" XDG_RUNTIME_DIR="$work/runtime" XDG_CONFIG_HOME="$work/home/.config"
export XDG_CACHE_HOME="$work/home/.cache" XDG_DATA_HOME="$work/home/.local/share"
export XDG_STATE_HOME="$work/home/.local/state" QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
TEST_VERSION=$(jq -r .version "$repo/manifest.json")
export TEST_VERSION
mkdir -p "$HOME/.local/bin" "$XDG_RUNTIME_DIR" "$work/qs"
chmod 700 "$XDG_RUNTIME_DIR"
for module in /usr/share/omarchy/shell/*; do
  if [[ -d "$module" ]]; then ln -s "$module" "$work/qs/"; fi
done
cp -r "$repo/plugin" "$work/qs/"
cat >"$HOME/.local/bin/capsule" <<'CLI'
#!/usr/bin/env bash
set -eu
case "$*" in
  "--json status --brief")
    if [[ ! -e "$HOME/status" ]]; then touch "$HOME/status"; exit 1; fi
    echo '{"ok":true,"data":{"total":2,"updates_available":1,"cli_version":"'"$TEST_VERSION"'","settings":{"watch_folder":false,"auto_check_enabled":false}}}'
    ;;
  "--json list --all --summary")
    if [[ ! -e "$HOME/list" ]]; then touch "$HOME/list"; exit 1; fi
    echo '{"ok":true,"data":{"items":[{"id":"one","update_available":true},{"id":"two"}]}}'
    ;;
  *) exit 2 ;;
esac
CLI
chmod +x "$HOME/.local/bin/capsule"
cat >"$work/qs/shell.qml" <<'QML'
import QtQuick
import Quickshell
import "plugin/lib/Store.js" as Store

ShellRoot {
  Loader { id: widget; source: "plugin/BarWidget.qml" }
  Loader { id: service; active: false; source: "plugin/Service.qml" }
  Timer {
    interval: 50
    running: true
    repeat: true
    property bool sawCountBeforeList: false
    property bool reloaded: false
    onTriggered: {
      if (!service.active) service.active = true
      if (!widget.item || !widget.item.countReady) return
      if (widget.item.installedCount !== 2 || widget.item.updateCount !== 1) {
        console.error("Count lost")
        Qt.quit()
        return
      }
      if (Store.data.items.length === 0) sawCountBeforeList = true
      if (!sawCountBeforeList || Store.data.items.length !== 2 || Store.data.error) return
      if (!reloaded) {
        reloaded = true
        widget.active = false
        widget.active = true
        return
      }
      console.log("Capsule counter recovered without clicking")
      Qt.quit()
    }
  }
}
QML
if ! timeout 10s qs -p "$work/qs" --no-color >"$work/results" 2>&1 ||
    ! grep -q 'Capsule counter recovered without clicking' "$work/results"; then
  cat "$work/results"
  exit 1
fi
