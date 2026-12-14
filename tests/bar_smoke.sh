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

# Regression: upgrading plugin over an older 0.4.0 CLI must load the library immediately
# (never stuck on "Loading AppImages..."), auto-rebuild once without clicking, and reset
# transient building state if the service is destroyed.
upwork="$work/upgrade"
mkdir -p "$upwork/home/.local/bin" "$upwork/plugin" "$upwork/qs"
for module in /usr/share/omarchy/shell/*; do
  if [[ -d "$module" ]]; then ln -s "$module" "$upwork/qs/"; fi
done
cp -r "$repo/plugin" "$upwork/qs/"
cat >"$upwork/plugin/install.sh" <<'INST'
#!/usr/bin/env bash
set -eu
[[ "${1:-}" == "--binary-only" ]] || exit 9
count=0
[[ -f "$HOME/build-count" ]] && count=$(cat "$HOME/build-count")
echo $((count + 1)) >"$HOME/build-count"
sleep 0.25
cat >"$HOME/.local/bin/capsule" <<'NEWCLI'
#!/usr/bin/env bash
set -eu
case "$*" in
  "--json status --brief")
    echo '{"ok":true,"data":{"total":2,"updates_available":1,"cli_version":"'"$TEST_VERSION"'","settings":{"watch_folder":false,"auto_check_enabled":false}}}'
    ;;
  "--json list --all --summary")
    echo '{"ok":true,"data":{"items":[{"id":"one","update_available":true},{"id":"two"}]}}'
    ;;
  *) exit 2 ;;
esac
NEWCLI
chmod +x "$HOME/.local/bin/capsule"
INST
chmod +x "$upwork/plugin/install.sh"
cat >"$upwork/home/.local/bin/capsule" <<'OLDCLI'
#!/usr/bin/env bash
set -eu
case "$*" in
  "--json status --brief")
    echo '{"ok":true,"data":{"total":2,"updates_available":0,"cli_version":"0.4.0"}}'
    ;;
  "--json list --all --summary")
    echo '{"ok":true,"data":[{"id":"one","name":"One"},{"id":"two","name":"Two"}]}'
    ;;
  "--json settings")
    echo '{"ok":true,"data":{"watch_folder":false,"auto_check_enabled":false}}'
    ;;
  *) exit 2 ;;
esac
OLDCLI
chmod +x "$upwork/home/.local/bin/capsule"
cat >"$upwork/qs/shell.qml" <<QML
import QtQuick
import Quickshell
import "plugin/lib/Store.js" as Store

ShellRoot {
  Loader {
    id: service
    Component.onCompleted: {
      setSource("plugin/Service.qml", { manifest: { version: "$TEST_VERSION", __sourceDir: "$upwork/plugin" } })
    }
  }
  Timer {
    interval: 40
    running: true
    repeat: true
    property bool sawLegacyItems: false
    property bool sawAutoBuild: false
    property bool sawUpgraded: false
    onTriggered: {
      if (Store.data.cliVersion === "0.4.0" && Store.data.items.length === 2) sawLegacyItems = true
      if (Store.data.cliBuilding) sawAutoBuild = true
      if (!sawUpgraded && Store.data.cliVersion === "$TEST_VERSION" && !Store.data.cliBuilding &&
          Store.data.items.length === 2 && !Store.data.error) {
        sawUpgraded = true
        // Verify destruction resets stuck cliBuilding state
        Store.setCliBuilding(true)
        service.active = false
        return
      }
      if (sawUpgraded && !service.active) {
        if (sawLegacyItems && sawAutoBuild && !Store.data.cliBuilding) {
          console.log("Capsule auto-upgraded CLI cleanly")
        } else {
          console.error("Failed flags:", sawLegacyItems, sawAutoBuild, Store.data.cliBuilding)
        }
        Qt.quit()
      }
    }
  }
}
QML
if ! HOME="$upwork/home" timeout 10s qs -p "$upwork/qs" --no-color >"$upwork/results" 2>&1 ||
    ! grep -q 'Capsule auto-upgraded CLI cleanly' "$upwork/results" ||
    [[ "$(cat "$upwork/home/build-count" 2>/dev/null || echo 0)" != "1" ]]; then
  cat "$upwork/results"
  echo "build-count=$(cat "$upwork/home/build-count" 2>/dev/null || echo missing)"
  exit 1
fi
