import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons as Commons
import "lib/Store.js" as Store

// Persistent session service for Capsule.
// Owns all long-running backend processes (list, sync, inotify watch, parallel
// ETag update check, streaming NDJSON updates, repo install, rollback, remove,
// settings, backup cleanup, export/import, and 1-click CLI build) so closing
// Panel.qml never interrupts active work.
Item {
  id: root

  Commons.Translations {
    id: strings
    directory: Qt.resolvedUrl("i18n")
  }

  property bool ready: false
  property bool repeatList: false
  property int retryDelay: 500
  property string refreshError: ""
  property bool restartWatcher: false
  property string watchedFolder: ""
  property bool noBackup: false
  property var shell: null
  property var manifest: null
  property string omarchyPath: Quickshell.env("OMARCHY_PATH") || ""

  readonly property string homeDir: Quickshell.env("HOME") || ""
  readonly property string capsuleBin: homeDir + "/.local/bin/capsule"
  readonly property string pluginDir: {
    if (manifest && manifest.__sourceDir) return String(manifest.__sourceDir)
    return homeDir + "/.config/omarchy/plugins/io.github.murilocb.capsule"
  }

  property var updateQueue: []
  property var actionQueue: []
  property string currentUpdateId: ""
  property bool currentUpdateAllowUnverified: false

  property string listStdout: ""
  property string statusStdout: ""
  property string settingsStdout: ""
  property string checkStdout: ""
  property string syncStdout: ""
  property string actionStdout: ""
  property string actionKind: ""
  property string actionLabel: ""
  property string buildOutputTail: ""

  // Coalesce watcher, action and panel refreshes into one process and /proc scan.
  function refreshList() {
    if (!ready) return
    if (listProc.running) { repeatList = true; return }
    if (!refreshTimer.running) refreshTimer.start()
  }

  Timer {
    id: refreshTimer
    interval: 60
    onTriggered: {
      if (!root.ready) return
      root.listStdout = ""
      listProc.running = true
    }
  }

  function retryRefresh(error) {
    refreshError = error || strings.t("service.failed")
    Store.setError(refreshError)
    retryTimer.interval = retryDelay
    retryDelay = Math.min(30000, retryDelay * 2)
    retryTimer.restart()
  }

  function refreshSucceeded() {
    retryTimer.stop()
    retryDelay = 500
    if (refreshError && Store.data.error === refreshError) Store.clearMessages()
    refreshError = ""
  }

  Timer {
    id: retryTimer
    onTriggered: {
      if (root.ready) root.refreshList()
      else root.initialize()
    }
  }

  function loadSettings() {
    if (settingsProc.running) return
    settingsStdout = ""
    settingsProc.command = [capsuleBin, "--json", "settings"]
    settingsProc.running = true
  }

  function buildAndInstallCli() {
    if (buildProc.running) return
    buildOutputTail = ""
    Store.setCliBuilding(true)
    Store.setNotice(strings.t("service.building"))
    buildProc.command = [pluginDir + "/install.sh", "--binary-only"]
    buildProc.running = true
  }

  function syncFolder(importLegacy) {
    if (!ready || syncProc.running) return
    syncStdout = ""
    Store.setSyncing(true)
    var args = [capsuleBin, "--json", "sync"]
    if (importLegacy) args.push("--import-legacy")
    syncProc.command = args
    syncProc.running = true
  }

  function checkUpdates(targetId, notifyUser) {
    if (!ready || checkProc.running) return
    checkStdout = ""
    Store.setChecking(true)
    var args = [capsuleBin, "--json", "check"]
    if (targetId && targetId.length > 0) args.push(targetId)
    if (notifyUser) args.push("--notify")
    checkProc.command = args
    checkProc.running = true
  }

  function queueUpdate(appId, allowUnverified) {
    if (!ready || !appId) return
    for (var i = 0; i < updateQueue.length; i++) {
      if (updateQueue[i].id === appId) return
    }
    if (currentUpdateId === appId) return

    Store.setJobProgress(appId, {
      stage: "queued",
      percent: 0,
      downloaded: 0,
      total: 0,
      usedDelta: false,
      message: "Queued..."
    })
    updateQueue.push({ id: appId, allowUnverified: !!allowUnverified })
    pumpUpdateQueue()
  }

  function updateAll() {
    var items = Store.data.items || []
    for (var i = 0; i < items.length; i++) {
      if (Store.canBulkUpdate(items[i])) queueUpdate(items[i].id, false)
    }
  }

  function pumpUpdateQueue() {
    if (updateProc.running || updateQueue.length === 0) return
    var next = updateQueue.shift()
    noBackup = false
    currentUpdateId = next.id
    currentUpdateAllowUnverified = next.allowUnverified

    var args = [capsuleBin, "--json", "update", next.id]
    if (next.allowUnverified) args.push("--allow-unverified")
    Store.setJobProgress(next.id, {
      stage: "starting",
      percent: 0,
      downloaded: 0,
      total: 0,
      usedDelta: false,
      message: "Starting update..."
    })
    updateProc.command = args
    updateProc.running = true
  }

  function launchApp(appId, newInstance) {
    if (!appId) return
    var args = [capsuleBin, "launch", appId]
    if (newInstance) args.push("--new-instance")
    Quickshell.execDetached(args)
    launchRefreshTimer.restart()
  }

  function launchAction(appId, actionId) {
    if (!appId || !actionId) return
    Quickshell.execDetached([capsuleBin, "launch", appId, "--action", actionId])
    launchRefreshTimer.restart()
  }

  function openFolder(filePath) {
    var dir = Store.dirnameOf(filePath)
    if (dir) Quickshell.execDetached(["xdg-open", dir])
  }

  function openUrl(url) {
    if (url && String(url).length > 0) Quickshell.execDetached(["xdg-open", String(url)])
  }

  function copyToClipboard(text, label) {
    if (!text) return
    Quickshell.execDetached(["wl-copy", "--", String(text)])
    Store.setNotice(strings.t("service.copied").arg(label || ""))
  }

  function quitApp(appId, appName) {
    runAction("quit", appName || appId, [capsuleBin, "--json", "quit", appId])
  }

  function rollbackApp(appId, appName) {
    runAction("rollback", appName || appId, [capsuleBin, "--json", "rollback", appId])
  }

  function removeApp(appId, appName, moveToTrash, dataDirs) {
    var args = [capsuleBin, "--json", "remove", appId]
    if (moveToTrash) args.push("--trash")
    if (dataDirs) dataDirs.forEach(function(path) { args.push("--data-dir", path) })
    runAction("remove", appName || appId, args)
  }

  function extractApp(appId, appName) {
    if (!appId) return
    runAction("extract", appName || appId, [capsuleBin, "--json", "extract", appId])
  }

  function runDoctor(fix, refreshIcons) {
    var args = [capsuleBin, "--json", "doctor"]
    if (fix) args.push("--fix")
    if (refreshIcons) args.push("--refresh-icons")
    runAction("doctor", "library", args)
  }

  function toggleFavorite(appId, appName, fav) {
    runAction("favorite", appName || appId, [
      capsuleBin, "--json", "config", appId, "--favorite", fav ? "true" : "false"
    ])
  }

  function setCustomIcon(appId, appName, imagePath) {
    if (!appId || !imagePath) return
    runAction("set-icon", appName || appId, [capsuleBin, "--json", "set-icon", appId, imagePath])
  }

  function resetIcon(appId, appName) {
    if (!appId) return
    runAction("reset-icon", appName || appId, [capsuleBin, "--json", "reset-icon", appId])
  }

  function renameApp(appId, newName) {
    if (!appId) return
    var trimmed = String(newName || "").trim()
    var args = [capsuleBin, "--json", "rename", appId]
    if (trimmed.length > 0) args.push(trimmed)
    else args.push("--reset")
    runAction("rename", trimmed || appId, args)
  }

  function setHidden(appId, appName, hidden) {
    if (!appId) return
    runAction(hidden ? "hide" : "unhide", appName || appId, [
      capsuleBin, "--json", hidden ? "hide" : "unhide", appId
    ])
  }

  function integrateSource(source, inPlace, nameOverride, allowUnverified) {
    var args = [capsuleBin, "--json", "integrate", source]
    if (inPlace) args.push("--in-place")
    if (allowUnverified) args.push("--allow-unverified")
    if (nameOverride && nameOverride.trim().length > 0) {
      args.push("--name", nameOverride.trim())
    }
    runAction("integrate", source, args)
  }

  function saveSource(appId, appName, cfg) {
    var args = [capsuleBin, "--json", "source", appId]
    if (cfg.clear) {
      args.push("--clear")
    } else {
      if (cfg.kind) args.push("--kind", cfg.kind)
      args.push("--repo", cfg.repo || "")
      args.push("--url", cfg.url || "")
      args.push("--glob", cfg.glob || "")
      args.push("--tag-prefix", cfg.tagPrefix || "")
      args.push("--prereleases", cfg.prereleases ? "true" : "false")
      args.push("--allow-unverified", cfg.allowUnverified ? "true" : "false")
    }
    runAction("save-source", appName || appId, args)
  }

  function saveConfig(appId, appName, cfg) {
    var args = [capsuleBin, "--json", "config", appId]
    args.push("--args", cfg.args || "")
    args.push("--env-clear")
    var envPairs = Store.parseEnvText(cfg.envText || "")
    if (!envPairs) return Store.setError(strings.t("editor.badEnv"))
    if (cfg.sandbox && cfg.wrapper && cfg.wrapper.trim()) return Store.setError(strings.t("editor.conflict"))
    for (var i = 0; i < envPairs.length; i++) {
      args.push("--env", envPairs[i])
    }
    args.push("--wrapper", cfg.wrapper || "")
    args.push("--hidpi", cfg.hidpi || "auto")
    args.push("--wayland", cfg.wayland || "auto")
    args.push("--gamemode", cfg.gamemode ? "true" : "false")
    args.push("--mangohud", cfg.mangohud ? "true" : "false")
    args.push("--sandbox", cfg.sandbox ? "true" : "false")
    args.push("--extract-and-run", cfg.extractAndRun ? "true" : "false")
    args.push("--autostart", cfg.autostart ? "true" : "false")
    runAction("save-config", appName || appId, args)
  }

  function saveGlobalSettings(s) {
    var args = [capsuleBin, "--json", "settings"]
    if (s.appimages_dir) args.push("--appimages-dir", s.appimages_dir)
    args.push("--auto-check", s.auto_check_enabled ? "true" : "false")
    args.push("--interval", String(Math.max(5, Number(s.check_interval_minutes || 360))))
    args.push("--notify-updates", s.notify_updates ? "true" : "false")
    args.push("--keep-backup", s.keep_backup ? "true" : "false")
    args.push("--create-symlinks", s.create_symlinks ? "true" : "false")
    args.push("--watch-folder", s.watch_folder ? "true" : "false")
    runAction("save-settings", "settings", args)
  }

  function cleanupBackups() {
    runAction("cleanup-backups", "backups", [capsuleBin, "--json", "cleanup-backups"])
  }

  function exportLibrary(outputPath, omitEnv) {
    var dest = outputPath && outputPath.length > 0 ? outputPath : (homeDir + "/capsule-library.json")
    var args = [capsuleBin, "--json", "export", "--output", dest]
    if (omitEnv) args.push("--omit-env")
    runAction("export", dest, args)
  }

  function importLibrary(inputPath, includeLaunch, digest) {
    if (!inputPath || !digest) return
    var args = [capsuleBin, "--json", "import", inputPath, "--expect-sha256", digest]
    if (includeLaunch) args.push("--include-launch")
    runAction("import", inputPath, args)
  }

  function runAction(kind, label, cmd) {
    if (!ready) return Store.setError(strings.t("service.requireCli"))
    actionQueue.push({ kind: kind, label: label, cmd: cmd })
    pumpActionQueue()
  }

  function pumpActionQueue() {
    if (actionProc.running || actionQueue.length === 0) return
    var next = actionQueue.shift()
    actionKind = next.kind
    actionLabel = next.label
    actionStdout = ""
    actionProc.command = next.cmd
    actionProc.running = true
  }

  function armCheckTimer(initialDelay) {
    checkTimer.stop()
    var s = Store.data.settings
    if (!s || !s.auto_check_enabled) return
    var mins = initialDelay ? 2 : Math.max(5, Number(s.check_interval_minutes || 360))
    checkTimer.interval = mins * 60000
    checkTimer.restart()
  }

  function applySettings(settings, initial) {
    watcherRetry.stop()
    Store.setSettings(settings)
    armCheckTimer(initial)
    restartWatcher = !!settings.watch_folder && ready
    if (watchProc.running) {
      if (!restartWatcher || watchedFolder !== settings.appimages_dir) watchProc.running = false
      else restartWatcher = false
    } else if (restartWatcher) {
      startWatcher()
    }
  }

  function startWatcher() {
    restartWatcher = false
    watchedFolder = Store.data.settings.appimages_dir
    watchProc.running = true
  }

  function reportErrors(report) {
    if (!report || !report.errors || !report.errors.length) return false
    Store.setError(strings.t("service.partial").arg(String(report.errors.length)).arg(String(report.errors[0])))
    return true
  }

  function initialize() {
    ready = false
    retryTimer.stop()
    refreshTimer.stop()
    checkTimer.stop()
    restartWatcher = false
    watcherRetry.stop()
    watchProc.running = false
    executableProbe.running = true
  }

  Process {
    id: executableProbe
    command: ["/usr/bin/test", "-x", root.capsuleBin]
    onExited: function(code) {
      Store.setCliMissing(code !== 0)
      if (code === 0) {
        root.statusStdout = ""
        statusProc.running = true
      }
    }
  }

  // ---- Processes ----------------------------------------------------------

  Process {
    id: buildProc
    stdout: SplitParser {
      onRead: function(line) { root.buildOutputTail = line }
    }
    stderr: SplitParser {
      onRead: function(line) { root.buildOutputTail = line }
    }
    onExited: function(code) {
      Store.setCliBuilding(false)
      if (code === 0) {
        Store.setCliMissing(false)
        Store.setNotice(strings.t("service.built"))
        root.initialize()
      } else {
        Store.setError(strings.t("service.buildFailed").arg(root.buildOutputTail || String(code)))
      }
    }
  }

  Process {
    id: listProc
    command: [root.capsuleBin, "--json", "list", "--all", "--summary"]
    stdout: SplitParser {
      onRead: function(line) { root.listStdout += line + "\n" }
    }
    onExited: function(code) {
      var env = Store.parseEnvelope(root.listStdout)
      root.listStdout = ""
      if (code === 0 && env.ok && env.data && Array.isArray(env.data.items)) {
        Store.setItems(env.data.items, env.data)
        root.refreshSucceeded()
      } else root.retryRefresh(env.error)
      if (root.repeatList) {
        root.repeatList = false
        root.refreshList()
      }
    }
  }

  Process {
    id: statusProc
    command: [root.capsuleBin, "--json", "status", "--brief"]
    stdout: SplitParser {
      onRead: function(line) { root.statusStdout += line + "\n" }
    }
    onExited: function(code) {
      var env = Store.parseEnvelope(root.statusStdout)
      if (code !== 0 || !env.ok || !env.data || !Number.isInteger(env.data.total)) {
        root.retryRefresh(env.error)
        return
      }
      Store.setStatusMeta(env.data)
      if (Store.data.cliVersion !== Store.data.expectedVersion) return
      if (!env.data.settings) return root.retryRefresh(strings.t("service.failed"))
      root.refreshSucceeded()
      root.ready = true
      root.applySettings(env.data.settings, true)
      root.refreshList()
    }
  }

  Process {
    id: settingsProc
    stdout: SplitParser {
      onRead: function(line) { root.settingsStdout += line + "\n" }
    }
    onExited: function(code) {
      var env = Store.parseEnvelope(root.settingsStdout)
      if (code === 0 && env.ok && env.data) root.applySettings(env.data, false)
      else Store.setError(env.error || strings.t("service.failed"))
    }
  }

  Process {
    id: syncProc
    stdout: SplitParser {
      onRead: function(line) { root.syncStdout += line + "\n" }
    }
    onExited: function(code) {
      Store.setSyncing(false)
      var env = Store.parseEnvelope(root.syncStdout)
      if (env.ok && env.data) {
        var added = env.data.added ? env.data.added.length : 0
        var imported = env.data.imported_legacy_sources || 0
        if (!root.reportErrors(env.data))
          Store.setNotice(strings.t("service.synced").arg(String(added)).arg(String(imported)))
      } else Store.setError(env.error || strings.t("service.failed"))
      root.refreshList()
    }
  }

  Process {
    id: checkProc
    stdout: SplitParser {
      onRead: function(line) { root.checkStdout += line + "\n" }
    }
    onExited: function(code) {
      Store.setChecking(false)
      var env = Store.parseEnvelope(root.checkStdout)
      if (env.ok && Array.isArray(env.data)) {
        var checked = env.data.filter(function(r) { return r.status !== "no_source" })
        var errors = checked.filter(function(r) { return r.status === "error" })
        var updates = checked.filter(function(r) { return r.status === "update_available" })
        var summary = strings.t("service.checked").arg(String(checked.length))
          .arg(String(updates.length)).arg(String(errors.length))
        var manual = updates.filter(function(r) { return r.version_differs })
        if (manual.length) summary += " · " + strings.t("service.manual").arg(String(manual.length))
        if (errors.length) Store.setError(summary + " · " + errors[0].app_id + " — " + errors[0].error)
        else Store.setNotice(checked.length ? summary : strings.t("service.noSources"))
      } else Store.setError(env.error || strings.t("service.failed"))
      root.refreshList()
      root.armCheckTimer(false)
    }
  }

  // Streaming NDJSON updater process (survives Panel close!)
  Process {
    id: updateProc
    stdout: SplitParser {
      onRead: function(line) {
        var trimmed = line.trim()
        if (!trimmed || trimmed[0] !== "{") return
        try {
          var ev = JSON.parse(trimmed)
          if (ev.event === "stage" || ev.event === "progress") {
            Store.setJobProgress(ev.app_id || root.currentUpdateId, {
              stage: ev.stage || "downloading",
              percent: ev.percent !== undefined && ev.percent !== null ? ev.percent : 0,
              downloaded: ev.downloaded || 0,
              total: ev.total || 0,
              usedDelta: !!ev.used_delta,
              message: ev.message || ""
            })
          } else if (ev.event === "error" && ev.message) {
            Store.setError(ev.message)
          } else if (ev.ok && ev.data && ev.data.updated && ev.data.updated.length) {
            root.noBackup = ev.data.updated[0].backup_saved === false
          } else if (ev.ok === false && ev.error) {
            Store.setError(ev.error)
          }
        } catch (e) {}
      }
    }
    onExited: function(code) {
      var doneId = root.currentUpdateId
      root.currentUpdateId = ""
      Store.setJobProgress(doneId, null)
      if (code === 0) {
        Store.setNotice(strings.t(root.noBackup ? "service.noBackup" : "service.updated").arg(doneId))
      }
      root.refreshList()
      root.pumpUpdateQueue()
    }
  }

  Process {
    id: actionProc
    stdout: SplitParser {
      onRead: function(line) { root.actionStdout += line + "\n" }
    }
    onExited: function(code) {
      var env = Store.parseEnvelope(root.actionStdout)
      if (code === 0 && env.ok) {
        if (root.actionKind === "rollback") Store.setNotice(strings.t("service.reverted").arg(root.actionLabel))
        else if (root.actionKind === "remove") {
          var cleaned = env.data && env.data.cleaned_data
          Store.setNotice(strings.t(cleaned ? "service.cleaned" : "service.removed").arg(root.actionLabel))
        } else if (root.actionKind === "extract") {
          var outDir = env.data && env.data.output_dir ? String(env.data.output_dir) : ""
          if (outDir) Quickshell.execDetached(["xdg-open", outDir])
          Store.setNotice(strings.t("service.extracted").arg(root.actionLabel))
        } else if (root.actionKind === "doctor") {
          var issCount = env.data ? (env.data.issues_count || 0) : 0
          var fixCount = env.data ? (env.data.fixed_count || 0) : 0
          var remCount = env.data ? (env.data.unfixable_count || 0) : 0
          if (issCount === 0) Store.setNotice(strings.t("service.healthy"))
          else Store.setNotice(strings.t("service.repaired").arg(String(fixCount)).arg(String(issCount)).arg(String(remCount)))
        } else if (root.actionKind === "integrate") Store.setNotice(strings.t("service.integrated").arg(env.data && env.data.name ? env.data.name : root.actionLabel))
        else if (root.actionKind === "save-source" || root.actionKind === "save-config") Store.setNotice(strings.t("service.saved").arg(root.actionLabel))
        else if (root.actionKind === "save-settings") {
          if (env.data) root.applySettings(env.data, false)
          Store.setNotice(strings.t("service.settings"))
        } else if (root.actionKind === "cleanup-backups") {
          var freed = env.data ? Store.formatBytes(env.data.freed_bytes || 0) : "0 B"
          Store.setNotice(strings.t("service.freed").arg(freed))
        } else if (root.actionKind === "export") {
          Store.setNotice(strings.t("service.exported").arg(env.data && env.data.output ? env.data.output : root.actionLabel))
        } else if (root.actionKind === "import") {
          var rest = env.data && env.data.restored ? env.data.restored.length : 0
          root.loadSettings()
          if (!root.reportErrors(env.data)) Store.setNotice(strings.t("service.imported").arg(String(rest)))
        } else if (root.actionKind === "set-icon") {
          Store.setNotice(strings.t("service.icon").arg(root.actionLabel))
        } else if (root.actionKind === "reset-icon") {
          Store.setNotice(strings.t("service.reset").arg(root.actionLabel))
        } else if (root.actionKind === "rename") {
          Store.setNotice(strings.t("service.renamed").arg(env.data && env.data.name ? env.data.name : root.actionLabel))
        } else if (root.actionKind === "hide") {
          Store.setNotice(strings.t("service.hidden").arg(root.actionLabel))
        } else if (root.actionKind === "unhide") {
          Store.setNotice(strings.t("service.shown").arg(root.actionLabel))
        } else if (root.actionKind === "quit") Store.setNotice(strings.t("service.stopped").arg(root.actionLabel))
      } else if (env.error) {
        Store.setError(env.error)
      } else if (code !== 0) {
        Store.setError(strings.t("service.failed"))
      }
      if (root.actionQueue.length > 0) {
        root.pumpActionQueue()
      } else {
        root.refreshList()
      }
    }
  }

  Timer {
    id: watcherRetry
    interval: 3000
    onTriggered: {
      if (root.ready && Store.data.settings.watch_folder && !watchProc.running) {
        interval = Math.min(interval * 2, 60000)
        root.startWatcher()
      }
    }
  }

  // Native Linux inotify watcher (`capsule sync --watch`)
  Process {
    id: watchProc
    command: [root.capsuleBin, "--json", "sync", "--watch"]
    onExited: function(code) {
      if (root.restartWatcher) root.startWatcher()
      else if (root.ready && Store.data.settings.watch_folder) {
        Store.setError(strings.t("service.watchFailed"))
        watcherRetry.restart()
      }
    }
    stdout: SplitParser {
      onRead: function(line) {
        var trimmed = line.trim()
        if (!trimmed || trimmed[0] !== "{") return
        try {
          var ev = JSON.parse(trimmed)
          if (ev.event === "synced" || ev.event === "watching") {
            if (ev.event === "watching") {
              watcherRetry.interval = 3000
              if (Store.data.error === strings.t("service.watchFailed")) Store.clearMessages()
            }
            root.reportErrors(ev)
            root.refreshList()
          }
        } catch (e) {}
      }
    }
  }

  Timer {
    id: checkTimer
    repeat: false
    onTriggered: root.checkUpdates("", true)
  }

  Timer {
    id: launchRefreshTimer
    interval: 1200
    repeat: false
    onTriggered: root.refreshList()
  }

  Component.onCompleted: {
    if (manifest && manifest.version) Store.setExpectedVersion(String(manifest.version))
    Store.registerService(root)
    initialize()
  }

  Component.onDestruction: {
    ready = false
    restartWatcher = false
    watchProc.running = false
    Store.unregisterService(root)
  }
}
