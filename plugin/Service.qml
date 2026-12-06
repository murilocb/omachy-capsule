import QtQuick
import Quickshell
import Quickshell.Io
import "lib/Store.js" as Store

// Persistent session service for Capsule.
// Owns all long-running backend processes (list, sync, inotify watch, parallel
// ETag update check, streaming NDJSON updates, rollback, integrate, remove) so
// closing Panel.qml never interrupts downloads or leaves orphaned jobs.
Item {
  id: root

  property var shell: null
  property var manifest: null
  property string omarchyPath: Quickshell.env("OMARCHY_PATH") || ""

  readonly property string homeDir: Quickshell.env("HOME") || ""
  readonly property string capsuleBin: homeDir + "/.local/bin/capsule"

  property var updateQueue: []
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

  function refreshList() {
    if (listProc.running) return
    listStdout = ""
    listProc.command = [capsuleBin, "--json", "list"]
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

  function quitApp(appId, appName) {
    runAction("quit", appName || appId, [capsuleBin, "--json", "quit", appId])
  }

  function rollbackApp(appId, appName) {
    runAction("rollback", appName || appId, [capsuleBin, "--json", "rollback", appId])
  }

  function removeApp(appId, appName, moveToTrash) {
    var args = [capsuleBin, "--json", "remove", appId]
    if (moveToTrash) args.push("--trash")
    runAction("remove", appName || appId, args)
  }

  function integrateSource(source, inPlace, nameOverride) {
    var args = [capsuleBin, "--json", "integrate", source]
    if (inPlace) args.push("--in-place")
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
    args.push("--hidpi", cfg.hidpi || "auto")
    args.push("--wayland", cfg.wayland || "auto")
    args.push("--gamemode", cfg.gamemode ? "true" : "false")
    args.push("--mangohud", cfg.mangohud ? "true" : "false")
    args.push("--sandbox", cfg.sandbox ? "true" : "false")
    args.push("--extract-and-run", cfg.extractAndRun ? "true" : "false")
    runAction("save-config", appName || appId, args)
  }

  function runAction(kind, label, cmd) {
    if (actionProc.running) {
      Store.setError("Another action is currently running")
      return
    }
    actionKind = kind
    actionLabel = label
    actionStdout = ""
    actionProc.command = cmd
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
        if (added > 0) Store.setNotice("Synced +" + added + " AppImage(s)")
      } else if (code !== 0 && env.error) {
        Store.setError(env.error)
      }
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
        var updates = 0
        for (var i = 0; i < env.data.length; i++) {
          if (env.data[i].status === "update_available") updates += 1
        }
        if (updates > 0) {
          Store.setNotice(updates + " update(s) available")
        }
      } else if (code !== 0 && env.error) {
        Store.setError(env.error)
      }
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
        else if (root.actionKind === "remove") Store.setNotice("Removed " + root.actionLabel)
        else if (root.actionKind === "integrate") Store.setNotice("Integrated " + (env.data && env.data.name ? env.data.name : root.actionLabel))
        else if (root.actionKind === "save-source" || root.actionKind === "save-config") Store.setNotice("Saved " + root.actionLabel)
        else if (root.actionKind === "quit") Store.setNotice("Stopped " + root.actionLabel)
      } else if (env.error) {
        Store.setError(env.error)
      } else if (code !== 0) {
        Store.setError("Action failed (" + root.actionKind + ")")
      }
      root.refreshList()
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
