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

# Regression: SettingsView Clear backups and ReviewView Trash + data (both with 0 folders
# selected and with a selected data folder) must invoke the CLI cleanly through Service.qml.
actwork="$work/actions"
mkdir -p "$actwork/home/.local/bin" "$actwork/qs"
for module in /usr/share/omarchy/shell/*; do
  if [[ -d "$module" ]]; then ln -s "$module" "$actwork/qs/"; fi
done
cp -r "$repo/plugin" "$actwork/qs/"
cat >"$actwork/home/.local/bin/capsule" <<'ACTCLI'
#!/usr/bin/env bash
set -eu
echo "$*" >>"$HOME/actions.log"
case "$*" in
  "--json status --brief")
    now_iso=$(date -u -d '5 minutes ago' +%Y-%m-%dT%H:%M:%SZ)
    echo '{"ok":true,"data":{"total":2,"updates_available":0,"cli_version":"'"$TEST_VERSION"'","last_checked_at":"'"$now_iso"'","settings":{"watch_folder":false,"auto_check_enabled":true,"check_interval_minutes":360}}}'
    ;;
  "--json list --all --summary")
    bc=2; [[ -e "$HOME/backups_cleared" ]] && bc=0
    echo '{"ok":true,"data":{"apps_total_bytes":1000,"backups_count":'"$bc"',"backups_total_bytes":500,"items":[{"id":"alpha","name":"Alpha"},{"id":"beta","name":"Beta"}]}}'
    ;;
  "--json cleanup-backups")
    touch "$HOME/backups_cleared"
    echo '{"ok":true,"data":{"removed_count":2,"freed_bytes":500}}'
    ;;
  "--json inspect-data alpha")
    echo '{"ok":true,"data":{"app_id":"alpha","dirs":[],"total_bytes":0}}'
    ;;
  "--json inspect-data beta")
    echo '{"ok":true,"data":{"app_id":"beta","dirs":[{"kind":"config","path":"/tmp/cfg/beta","size_bytes":42}],"total_bytes":42}}'
    ;;
  "--json remove alpha --trash")
    echo '{"ok":true,"data":{"removed":"alpha","name":"Alpha","trashed":true,"cleaned_data":false}}'
    ;;
  "--json remove beta --trash --data-dir /tmp/cfg/beta")
    echo '{"ok":true,"data":{"removed":"beta","name":"Beta","trashed":true,"cleaned_data":true}}'
    ;;
  "--json source alpha --kind github --repo bad --url  --glob  --tag-prefix  --prereleases false --allow-unverified false --pin false")
    echo '{"ok":false,"error":"invalid repository format (expected owner/repo): bad"}'
    exit 1
    ;;
  "--json config alpha --args  --env-clear --wrapper  --hidpi auto --wayland auto --gamemode false --mangohud false --sandbox false --sandbox-net true --sandbox-strict-dev false --sandbox-paths  --portable-home false --extract-and-run false --wm-class  --autostart false --autostart-delay 0")
    echo '{"ok":true,"data":{"app_id":"alpha"}}'
    ;;
  *) exit 2 ;;
esac
ACTCLI
chmod +x "$actwork/home/.local/bin/capsule"
cat >"$actwork/qs/shell.qml" <<'QML'
import QtQuick
import QtQuick.Layouts
import Quickshell
import qs.Commons
import qs.Ui
import "plugin" as Cap
import "plugin/lib/Store.js" as Store

ShellRoot {
  Cap.Service { id: svc }
  QtObject {
    id: host
    property bool cliMissing: false
    property bool cliOutdated: false
    property string activeView: "settings"
    property string setDir: "/tmp"
    property string setInterval: "360"
    property bool setAutoCheck: false
    property bool setNotify: false
    property bool setKeepBackup: true
    property bool setSymlinks: true
    property bool setWatchFolder: false
    property string setGithubToken: ""
    property string setGitlabToken: ""
    property bool setHasGithubToken: false
    property bool setHasGitlabToken: false
    property bool setClearGithubToken: false
    property bool setClearGitlabToken: false
    property real appsTotalBytes: 1000
    property int backupsCount: 2
    property real backupsTotalBytes: 500
    property color fg: "#ffffff"
    property color fgDim: "#aaaaaa"
    property color accentCol: "#00ffaa"
    property color urgentCol: "#ff5555"
    property color borderHairline: "#333333"
    property color subtleFill: "#111111"
    property string fontFam: "sans-serif"
    property string capsuleBin: svc.capsuleBin
    function openView(v) { activeView = v }
    function startFilePick(m, a, b) {}
    function service() { return Store.service() }
    function reportError(m) { Store.setError(m) }
  }
  Translations { id: cat; directory: Qt.resolvedUrl("plugin/i18n") }
  Item {
    width: 780; height: 550
    ColumnLayout {
      anchors.fill: parent
      Cap.SettingsView { id: sv; host: host; catalog: cat }
      Cap.ReviewView { id: rv; host: host; catalog: cat }
    }
  }
  function findBtn(item, txt) {
    if (!item) return null
    if (item.text === txt && item.toString().indexOf("Button") >= 0) return item
    var kids = item.children || []
    for (var i = 0; i < kids.length; i++) {
      var r = findBtn(kids[i], txt)
      if (r) return r
    }
    return null
  }
  property int step: 0
  Timer {
    interval: 80
    running: true
    repeat: true
    onTriggered: {
      if (!svc.ready || Store.data.items.length === 0) return
      if (step === 0) {
        if (!Store.data.lastCheckedAt) { console.error("Missing lastCheckedAt from status --brief"); Qt.quit(); return }
        var expectedDelay = Store.nextCheckDelayMs(Store.data.lastCheckedAt, 360, true)
        if (expectedDelay < 300 * 60000) { console.error("Check timer fired too early:", expectedDelay); Qt.quit(); return }
        step = 1
        var cb = findBtn(sv, cat.t("settings.clearBackups"))
        if (!cb) { console.error("Missing Clear backups button"); Qt.quit(); return }
        cb.clicked()
        return
      }
      if (step === 1) {
        if (Store.data.backupsCount !== 0) return
        step = 2
        rv.begin("cleanup", "alpha", "Alpha")
        return
      }
      if (step === 2) {
        if (!rv.report || rv.report.app_id !== "alpha") return
        var b0 = findBtn(rv, cat.t("menu.confirmRemove"))
        if (!b0 || !b0.enabled) { console.error("Confirm button disabled with 0 folders"); Qt.quit(); return }
        step = 3
        b0.clicked()
        return
      }
      if (step === 3) {
        step = 4
        rv.begin("cleanup", "beta", "Beta")
        return
      }
      if (step === 4) {
        if (!rv.report || rv.report.app_id !== "beta") return
        rv.togglePath("/tmp/cfg/beta")
        var b1 = findBtn(rv, cat.t("menu.confirmClean"))
        if (!b1 || !b1.enabled) { console.error("Confirm button disabled with selected folder"); Qt.quit(); return }
        step = 5
        b1.clicked()
        return
      }
      if (step === 5) {
        if (Store.data.notice.indexOf("Beta") < 0) return
        step = 6
        // Verify a failed queued action (saveSource) is not masked by a subsequent succeeding saveConfig
        svc.saveSource("alpha", "Alpha", { kind: "github", repo: "bad" })
        svc.saveConfig("alpha", "Alpha", { args: "", envText: "", wrapper: "", hidpi: "auto", wayland: "auto" })
        return
      }
      if (step === 6) {
        if (svc.actionQueue.length > 0 || svc.actionBatchError !== "") return
        if (Store.data.error.indexOf("invalid repository format") < 0 || Store.data.notice !== "") {
          console.error("Batch error was masked:", Store.data.error, Store.data.notice)
          Qt.quit()
          return
        }
        console.log("Capsule settings and review actions passed")
        Qt.quit()
      }
    }
  }
}
QML
if ! HOME="$actwork/home" timeout 10s qs -p "$actwork/qs" --no-color >"$actwork/results" 2>&1 ||
    ! grep -q 'Capsule settings and review actions passed' "$actwork/results" ||
    ! grep -qx -- '--json cleanup-backups' "$actwork/home/actions.log" ||
    ! grep -qx -- '--json remove alpha --trash' "$actwork/home/actions.log" ||
    ! grep -qx -- '--json remove beta --trash --data-dir /tmp/cfg/beta' "$actwork/home/actions.log" ||
    ! grep -q -- '^--json config alpha ' "$actwork/home/actions.log"; then
  cat "$actwork/results"
  cat "$actwork/home/actions.log" 2>/dev/null || true
  exit 1
fi
