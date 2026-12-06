import QtQuick
import Quickshell
import Quickshell.Io
import "lib/Store.js" as Store

// Persistent session service for Capsule.
// Owns all long-running backend processes (list, sync, inotify watch, parallel
// ETag update check, streaming NDJSON updates, repo install, rollback, remove,
// settings, backup cleanup, export/import, and 1-click CLI build) so closing
// Panel.qml never interrupts active work.
Item {
  id: root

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

  function refreshList() {
    if (listProc.running) return
    listStdout = ""
    listProc.command = [capsuleBin, "--json", "list", "--all"]
    listProc.running = true
  }

  function refreshStatus() {
    if (statusProc.running) return
    statusStdout = ""
    statusProc.command = [capsuleBin, "--json", "status"]
    statusProc.running = true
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
    Store.setNotice("Building Capsule CLI (C++23)...")
    buildProc.command = [pluginDir + "/install.sh", "--binary-only"]
    buildProc.running = true
  }

  function syncFolder(importLegacy) {
    if (syncProc.running) return
    syncStdout = ""
    Store.setSyncing(true)
    var args = [capsuleBin, "--json", "sync"]
    if (importLegacy) args.push("--import-legacy")
    syncProc.command = args
    syncProc.running = true
  }

  function checkUpdates(targetId, notifyUser) {
    if (checkProc.running) return
    checkStdout = ""
    Store.setChecking(true)
    var args = [capsuleBin, "--json", "check"]
    if (targetId && targetId.length > 0) args.push(targetId)
    if (notifyUser) args.push("--notify")
    checkProc.command = args
    checkProc.running = true
  }

  function queueUpdate(appId, allowUnverified) {
    if (!appId) return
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
      if (items[i].update_available) {
        var allowUnv = items[i].update_source ? !!items[i].update_source.allow_unverified : false
        queueUpdate(items[i].id, allowUnv)
      }
    }
  }

  function pumpUpdateQueue() {
    if (updateProc.running || updateQueue.length === 0) return
    var next = updateQueue.shift()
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
    Store.setNotice("Copied " + (label || "to clipboard"))
  }

  function quitApp(appId, appName) {
    runAction("quit", appName || appId, [capsuleBin, "--json", "quit", appId])
  }

  function rollbackApp(appId, appName) {
    runAction("rollback", appName || appId, [capsuleBin, "--json", "rollback", appId])
  }

  function removeApp(appId, appName, moveToTrash, cleanData) {
    var args = [capsuleBin, "--json", "remove", appId]
    if (moveToTrash) args.push("--trash")
    if (cleanData) args.push("--clean-data")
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

  function exportLibrary(outputPath) {
    var dest = outputPath && outputPath.length > 0 ? outputPath : (homeDir + "/capsule-library.json")
    runAction("export", dest, [capsuleBin, "--json", "export", "--output", dest])
  }

  function importLibrary(inputPath, doInstall) {
    if (!inputPath) return
    var args = [capsuleBin, "--json", "import", inputPath]
    if (doInstall) args.push("--install")
    runAction("import", inputPath, args)
  }

  function runAction(kind, label, cmd) {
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

  function startWatcher() {
    var s = Store.data.settings
    if (s && s.watch_folder && !watchProc.running && !Store.data.cliMissing) {
      watchProc.command = [capsuleBin, "sync", "--watch"]
      watchProc.running = true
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
        Store.setNotice("Capsule CLI built and installed!")
        root.refreshStatus()
        root.refreshList()
        root.loadSettings()
      } else {
        Store.setError("Build failed: " + (root.buildOutputTail || ("exit " + code)))
      }
    }
  }

  Process {
    id: listProc
    stdout: SplitParser {
      onRead: function(line) { root.listStdout += line + "\n" }
    }
    onExited: function(code) {
      if (code === 127) {
        Store.setCliMissing(true)
        return
      }
      var env = Store.parseEnvelope(root.listStdout)
      if (env.ok && Array.isArray(env.data)) {
        Store.setItems(env.data)
      }
    }
  }

  Process {
    id: statusProc
    stdout: SplitParser {
      onRead: function(line) { root.statusStdout += line + "\n" }
    }
    onExited: function(code) {
      if (code === 127) {
        Store.setCliMissing(true)
        return
      }
      var env = Store.parseEnvelope(root.statusStdout)
      if (env.ok && env.data) Store.setStatusMeta(env.data)
    }
  }

  Process {
    id: settingsProc
    stdout: SplitParser {
      onRead: function(line) { root.settingsStdout += line + "\n" }
    }
    onExited: function(code) {
      if (code === 127) {
        Store.setCliMissing(true)
        return
      }
      var env = Store.parseEnvelope(root.settingsStdout)
      if (env.ok && env.data) {
        Store.setSettings(env.data)
        root.armCheckTimer(true)
        root.startWatcher()
      }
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
        if (added > 0 || imported > 0) {
          Store.setNotice("Synced: +" + added + " added, " + imported + " legacy sources")
        } else {
          Store.setNotice("Library synced")
        }
      } else if (code !== 0 && env.error) {
        Store.setError(env.error)
      }
      root.refreshList()
      root.refreshStatus()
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
        var updates = 0
        for (var i = 0; i < env.data.length; i++) {
          if (env.data[i].status === "update_available") updates += 1
        }
        if (updates > 0) {
          Store.setNotice(updates + " update(s) available")
        } else {
          Store.setNotice("All AppImages are up to date")
        }
      } else if (code !== 0 && env.error) {
        Store.setError(env.error)
      }
      root.refreshList()
      root.refreshStatus()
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
        Store.setNotice("Updated " + doneId)
      }
      root.refreshList()
      root.refreshStatus()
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
        if (root.actionKind === "rollback") Store.setNotice("Rolled back " + root.actionLabel)
        else if (root.actionKind === "remove") {
          var cleaned = env.data && env.data.cleaned_data
          Store.setNotice("Removed " + root.actionLabel + (cleaned ? " (+ app data)" : ""))
        } else if (root.actionKind === "extract") {
          var outDir = env.data && env.data.output_dir ? String(env.data.output_dir) : ""
          if (outDir) Quickshell.execDetached(["xdg-open", outDir])
          Store.setNotice("Extracted " + root.actionLabel + (outDir ? (" -> " + outDir) : ""))
        } else if (root.actionKind === "doctor") {
          var issCount = env.data ? (env.data.issues_count || 0) : 0
          var fixCount = env.data ? (env.data.fixed_count || 0) : 0
          var remCount = env.data ? (env.data.unfixable_count || 0) : 0
          if (issCount === 0) Store.setNotice("Doctor: library is healthy")
          else Store.setNotice("Doctor: fixed " + fixCount + "/" + issCount + (remCount > 0 ? (" (" + remCount + " remaining)") : ""))
        } else if (root.actionKind === "integrate") Store.setNotice("Integrated " + (env.data && env.data.name ? env.data.name : root.actionLabel))
        else if (root.actionKind === "save-source" || root.actionKind === "save-config") Store.setNotice("Saved " + root.actionLabel)
        else if (root.actionKind === "save-settings") {
          if (env.data) Store.setSettings(env.data)
          root.armCheckTimer(false)
          Store.setNotice("Settings saved")
        } else if (root.actionKind === "cleanup-backups") {
          var freed = env.data ? Store.formatBytes(env.data.freed_bytes || 0) : "0 B"
          Store.setNotice("Cleared backups (" + freed + " freed)")
        } else if (root.actionKind === "export") {
          Store.setNotice("Exported to " + (env.data && env.data.output ? env.data.output : root.actionLabel))
        } else if (root.actionKind === "import") {
          var rest = env.data && env.data.restored ? env.data.restored.length : 0
          Store.setNotice("Imported " + rest + " app config(s)")
        } else if (root.actionKind === "set-icon") {
          Store.setNotice("Updated icon for " + root.actionLabel)
        } else if (root.actionKind === "reset-icon") {
          Store.setNotice("Restored original icon for " + root.actionLabel)
        } else if (root.actionKind === "rename") {
          Store.setNotice("Renamed to " + (env.data && env.data.name ? env.data.name : root.actionLabel))
        } else if (root.actionKind === "hide") {
          Store.setNotice("Hidden " + root.actionLabel + " from launcher")
        } else if (root.actionKind === "unhide") {
          Store.setNotice("Shown " + root.actionLabel + " in launcher")
        } else if (root.actionKind === "quit") Store.setNotice("Stopped " + root.actionLabel)
      } else if (env.error) {
        Store.setError(env.error)
      } else if (code !== 0) {
        Store.setError("Action failed (" + root.actionKind + ")")
      }
      if (root.actionQueue.length > 0) {
        root.pumpActionQueue()
      } else {
        root.refreshList()
        root.refreshStatus()
      }
    }
  }

  // Native Linux inotify watcher (`capsule sync --watch`)
  Process {
    id: watchProc
    stdout: SplitParser {
      onRead: function(line) {
        var trimmed = line.trim()
        if (!trimmed || trimmed[0] !== "{") return
        try {
          var ev = JSON.parse(trimmed)
          if (ev.event === "synced") {
            root.refreshList()
            root.refreshStatus()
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
    refreshList()
    refreshStatus()
    loadSettings()
  }

  Component.onDestruction: {
    watchProc.running = false
    Store.unregisterService(root)
  }
}
