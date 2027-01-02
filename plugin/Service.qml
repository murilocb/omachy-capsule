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
  property bool cliCompatible: false
  property bool repeatList: false
  property int retryDelay: 500
  property string refreshError: ""
  property bool restartWatcher: false
  property string watchedFolder: ""
  property bool noBackup: false
  property bool updateCancelled: false
  property bool updateSkipped: false
  property bool updateErrorSeen: false
  property string updateStderrTail: ""
  property string updateBatchError: ""
  property string actionBatchError: ""
  property bool checkWasAuto: false
  property var shell: null
  property var manifest: null
  onManifestChanged: {
    if (manifest && manifest.version) Store.setExpectedVersion(String(manifest.version))
  }
  property string omarchyPath: Quickshell.env("OMARCHY_PATH") || ""

  readonly property string homeDir: Quickshell.env("HOME") || ""
  readonly property string capsuleBin: homeDir + "/.local/bin/capsule"
  readonly property string pluginDir: {
    if (manifest && manifest.__sourceDir) {
      var d = String(manifest.__sourceDir)
      return d.indexOf("file://") === 0 ? d.slice(7) : d
    }
    return homeDir + "/.config/omarchy/plugins/io.github.murilocb.capsule"
  }

  property var updateQueue: []
  property var actionQueue: []
  property string currentUpdateId: ""

  property string listStdout: ""
  property string statusStdout: ""
  property string settingsStdout: ""
  property string checkStdout: ""
  property string syncStdout: ""
  property string actionStdout: ""
  property string actionStderrTail: ""
  property string actionKind: ""
  property string actionLabel: ""
  property string buildOutputTail: ""

  function resetTransient() {
    if (typeof Store.resetTransientState === "function") {
      Store.resetTransientState()
    } else {
      Store.setCliBuilding(false)
      Store.setChecking(false)
      Store.setSyncing(false)
      if (Store.data && Store.data.activeJobs) Store.data.activeJobs = {}
    }
  }

  function cliIsOutdated(cliVer, expVer) {
    if (typeof Store.isCliOutdated === "function") return Store.isCliOutdated(cliVer, expVer)
    var c = String(cliVer || "").trim()
    var e = String(expVer || "").trim()
    return c !== "" && e !== "" && c !== e
  }

  function setAutoAttempt(key) {
    if (typeof Store.setAutoBuildAttemptedFor === "function") Store.setAutoBuildAttemptedFor(key)
    else if (Store.data) Store.data.autoBuildAttemptedFor = String(key || "")
  }

  // Coalesce watcher, action and panel refreshes into one process and /proc scan.
  function refreshList() {
    if (!ready) {
      if (!executableProbe.running && !statusProc.running && !buildProc.running) {
        initialize()
      }
      return
    }
    if (listProc.running) { repeatList = true; return }
    if (!refreshTimer.running) refreshTimer.start()
  }

  Timer {
    id: refreshTimer
    interval: 60
    onTriggered: {
      if (!root.ready) return
      root.listStdout = ""
      listProc.inFlight = true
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
      else if (!buildProc.running) root.initialize()
    }
  }

  function handleCliStartFailure(errMsg) {
    ready = false
    cliCompatible = false
    Store.setCliMissing(true)
    Store.setError(errMsg || strings.t("service.requireCli"))
    if (!executableProbe.running && !statusProc.running) initialize()
  }

  function loadSettings() {
    if (settingsProc.running) return
    settingsStdout = ""
    settingsProc.command = [capsuleBin, "--json", "settings"]
    settingsProc.inFlight = true
    settingsProc.running = true
  }

  function buildAndInstallCli(isAuto) {
    if (buildProc.running) return
    retryTimer.stop()
    buildOutputTail = ""
    Store.setCliBuilding(true)
    if (isAuto && Store.data.cliVersion && Store.data.expectedVersion) {
      Store.setNotice(strings.t("service.updatingCli").arg(Store.data.cliVersion).arg(Store.data.expectedVersion))
    } else {
      Store.setNotice(strings.t("service.building"))
    }
    buildProc.command = ["/usr/bin/bash", pluginDir + "/install.sh", "--binary-only"]
    buildProc.inFlight = true
    buildProc.running = true
  }

  function syncFolder() {
    if (!ready || syncProc.running) return
    syncStdout = ""
    Store.setSyncing(true)
    syncProc.command = [capsuleBin, "--json", "sync"]
    syncProc.inFlight = true
    syncProc.running = true
  }

  function checkUpdates(targetId, notifyUser, autoTriggered) {
    if (!ready || checkProc.running) return
    checkStdout = ""
    checkWasAuto = !!autoTriggered
    Store.setChecking(true)
    var args = [capsuleBin, "--json", "check"]
    if (targetId && targetId.length > 0) args.push(targetId)
    if (notifyUser) args.push("--notify")
    checkProc.command = args
    checkProc.inFlight = true
    checkProc.running = true
  }

  function queueUpdate(appId, allowUnverified, versionTag, verifiedOnly, skipRunning) {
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
      speedBps: 0,
      etaSeconds: -1,
      message: strings.t("service.queued")
    })
    if (!updateProc.running && updateQueue.length === 0 && currentUpdateId === "") {
      updateBatchError = ""
    }
    updateQueue.push({
      id: appId,
      allowUnverified: !!allowUnverified,
      versionTag: String(versionTag || ""),
      verifiedOnly: !!verifiedOnly,
      skipRunning: !!skipRunning
    })
    pumpUpdateQueue()
  }

  function cancelUpdate(appId) {
    if (!appId) return
    for (var i = updateQueue.length - 1; i >= 0; i--) {
      if (updateQueue[i].id === appId) {
        updateQueue.splice(i, 1)
        Store.setJobProgress(appId, null)
        Store.setNotice(strings.t("service.cancelled").arg(appId))
        return
      }
    }
    if (currentUpdateId === appId && updateProc.running) {
      updateCancelled = true
      updateProc.running = false
    }
  }

  function updateAll() {
    var items = Store.data.items || []
    for (var i = 0; i < items.length; i++) {
      var ok = typeof Store.canBulkUpdate === "function"
        ? Store.canBulkUpdate(items[i])
        : (!items[i].hidden && !!items[i].update_available && !items[i].version_differs)
      if (ok) queueUpdate(items[i].id, false)
    }
  }

  function pumpUpdateQueue() {
    if (updateProc.running || updateQueue.length === 0) return
    var next = updateQueue.shift()
    noBackup = false
    updateCancelled = false
    updateSkipped = false
    updateErrorSeen = false
    updateStderrTail = ""
    currentUpdateId = next.id

    var args = [capsuleBin, "--json", "update", next.id]
    if (next.verifiedOnly) args.push("--verified-only")
    else if (next.allowUnverified) args.push("--allow-unverified")
    if (next.skipRunning) args.push("--skip-running")
    if (next.versionTag && next.versionTag.length > 0) args.push("--version", next.versionTag)
    Store.setJobProgress(next.id, {
      stage: "starting",
      percent: 0,
      downloaded: 0,
      total: 0,
      usedDelta: false,
      speedBps: 0,
      etaSeconds: -1,
      message: strings.t("service.startingUpdate")
    })
    updateProc.command = args
    updateProc.inFlight = true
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
    var u = String(url || "").trim()
    if (/^https:\/\//i.test(u)) Quickshell.execDetached(["xdg-open", u])
  }

  function quitApp(appId, appName) {
    runAction("quit", appName || appId, [capsuleBin, "--json", "quit", appId])
  }

  function rollbackApp(appId, appName) {
    runAction("rollback", appName || appId, [capsuleBin, "--json", "rollback", appId])
  }

  function removeApp(appId, appName, moveToTrash, dataDirs) {
    var cleanDirs = []
    if (dataDirs && typeof dataDirs.length === "number") {
      for (var i = 0; i < dataDirs.length; i++) {
        var p = String(dataDirs[i] || "").trim()
        if (p) cleanDirs.push(p)
      }
    }
    var hasDirs = cleanDirs.length > 0
    if (hasDirs && !cliCompatible) return Store.setError(strings.t("service.requireCli"))
    var args = [capsuleBin, "--json", "remove", appId]
    if (moveToTrash) args.push("--trash")
    for (var j = 0; j < cleanDirs.length; j++) args.push("--data-dir", cleanDirs[j])
    runAction("remove", appName || appId, args)
  }

  function runDoctor(fix, refreshIcons) {
    var args = [capsuleBin, "--json", "doctor"]
    if (fix) args.push("--fix")
    if (refreshIcons) args.push("--refresh-icons")
    runAction("doctor", "library", args)
  }

  function verifyLibrary() {
    if (!cliCompatible) return Store.setError(strings.t("service.requireCli"))
    runAction("verify", "library", [capsuleBin, "--json", "verify", "--all"])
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

  function integrateSource(source, inPlace, nameOverride, allowUnverified, sideBySide) {
    var args = [capsuleBin, "--json", "integrate", source]
    if (inPlace) args.push("--in-place")
    if (allowUnverified) args.push("--allow-unverified")
    if (sideBySide) args.push("--side-by-side")
    if (nameOverride && nameOverride.trim().length > 0) {
      args.push("--name", nameOverride.trim())
    }
    runAction("integrate", source, args)
  }

  function tryRunApp(filePath, useSandbox) {
    if (!filePath) return
    var args = [capsuleBin, "run", String(filePath)]
    if (useSandbox) args.push("--sandbox")
    Quickshell.execDetached(args)
    Store.setNotice(strings.t("service.trying"))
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
      args.push("--pin", cfg.pinned ? "true" : "false")
    }
    runAction("save-source", appName || appId, args)
  }

  function detectSource(appId, appName) {
    if (!appId) return
    if (!cliCompatible) return Store.setError(strings.t("service.requireCli"))
    runAction("detect-source", appName || appId, [capsuleBin, "--json", "source", appId, "--detect"])
  }

  function saveConfig(appId, appName, cfg) {
    var args = [capsuleBin, "--json", "config", appId]
    args.push("--args", cfg.args || "")
    args.push("--env-clear")
    var envPairs = Store.parseEnvText(cfg.envText || "")
    if (!envPairs) return Store.setError(strings.t("editor.badEnv"))
    if (cfg.sandbox && cfg.wrapper && cfg.wrapper.trim()) return Store.setError(strings.t("editor.conflict"))
    if (cfg.sandbox && cfg.portableHome) return Store.setError(strings.t("editor.portableConflict"))
    for (var i = 0; i < envPairs.length; i++) {
      args.push("--env", envPairs[i])
    }
    args.push("--wrapper", cfg.wrapper || "")
    args.push("--hidpi", cfg.hidpi || "auto")
    args.push("--wayland", cfg.wayland || "auto")
    args.push("--gamemode", cfg.gamemode ? "true" : "false")
    args.push("--mangohud", cfg.mangohud ? "true" : "false")
    args.push("--sandbox", cfg.sandbox ? "true" : "false")
    args.push("--sandbox-net", cfg.sandboxNet === false ? "false" : "true")
    args.push("--sandbox-strict-dev", cfg.sandboxStrictDev ? "true" : "false")
    args.push("--sandbox-paths", cfg.sandboxPaths || "")
    args.push("--portable-home", cfg.portableHome ? "true" : "false")
    args.push("--extract-and-run", cfg.extractAndRun ? "true" : "false")
    args.push("--wm-class", cfg.wmClass || "")
    args.push("--autostart", cfg.autostart ? "true" : "false")
    args.push("--autostart-delay", String(Math.max(0, Math.min(300, parseInt(cfg.autostartDelay, 10) || 0))))
    runAction("save-config", appName || appId, args)
  }

  function saveGlobalSettings(s) {
    var args = [capsuleBin, "--json", "settings"]
    if (s.appimages_dir) args.push("--appimages-dir", s.appimages_dir)
    args.push("--auto-check", s.auto_check_enabled ? "true" : "false")
    args.push("--interval", String(Math.max(5, Number(s.check_interval_minutes || 360))))
    args.push("--notify-updates", s.notify_updates ? "true" : "false")
    args.push("--keep-backup", s.keep_backup ? "true" : "false")
    args.push("--watch-folder", s.watch_folder ? "true" : "false")
    args.push("--auto-update-verified", s.auto_update_verified ? "true" : "false")
    var tokObj = {}
    var hasTok = false
    if (s.github_token !== undefined && s.github_token !== null) {
      tokObj.github = String(s.github_token)
      hasTok = true
    }
    if (s.gitlab_token !== undefined && s.gitlab_token !== null) {
      tokObj.gitlab = String(s.gitlab_token)
      hasTok = true
    }
    var stdinPayload = ""
    if (hasTok) {
      args.push("--tokens-stdin")
      stdinPayload = JSON.stringify(tokObj)
    }
    runAction("save-settings", "settings", args, stdinPayload)
  }

  function cleanupBackups() {
    runAction("cleanup-backups", "backups", [capsuleBin, "--json", "cleanup-backups"])
  }

  function exportLibrary(outputPath, omitEnv) {
    if (omitEnv && !cliCompatible) return Store.setError(strings.t("service.requireCli"))
    var dest = outputPath && outputPath.length > 0 ? outputPath : (homeDir + "/capsule-library.json")
    var args = [capsuleBin, "--json", "export", "--output", dest]
    if (omitEnv) args.push("--omit-env")
    runAction("export", dest, args)
  }

  function importLibrary(inputPath, includeLaunch, digest) {
    if (!cliCompatible) return Store.setError(strings.t("service.requireCli"))
    if (!inputPath || !digest) return
    var args = [capsuleBin, "--json", "import", inputPath, "--expect-sha256", digest]
    if (includeLaunch) args.push("--include-launch")
    runAction("import", inputPath, args)
  }

  function runAction(kind, label, cmd, stdinPayload) {
    if (!ready) {
      console.warn("Capsule runAction blocked (service not ready):", kind)
      return Store.setError(strings.t("service.requireCli"))
    }
    if (!actionProc.running && actionQueue.length === 0) {
      actionBatchError = ""
    }
    actionQueue.push({ kind: kind, label: label, cmd: cmd, stdinPayload: String(stdinPayload || "") })
    pumpActionQueue()
  }

  function pumpActionQueue() {
    if (actionProc.running || actionQueue.length === 0) return
    var next = actionQueue.shift()
    actionKind = next.kind
    actionLabel = next.label
    actionStdout = ""
    actionStderrTail = ""
    if (next.stdinPayload && next.stdinPayload.length > 0) {
      actionProc.pendingStdin = next.stdinPayload
      actionProc.stdinEnabled = true
      actionProc.command = next.cmd
      actionProc.inFlight = true
      actionProc.running = true
    } else {
      actionProc.pendingStdin = ""
      actionProc.stdinEnabled = false
      actionProc.inFlight = true
      actionProc.exec(next.cmd)
    }
  }

  function armCheckTimer(initialDelay) {
    checkTimer.stop()
    var s = Store.data.settings
    if (!ready || !cliCompatible || !s || !s.auto_check_enabled) return
    var delayMs = typeof Store.nextCheckDelayMs === "function"
      ? Store.nextCheckDelayMs(Store.data.lastCheckedAt, s.check_interval_minutes, !!initialDelay)
      : (initialDelay ? 2 : Math.max(5, Number(s.check_interval_minutes || 360))) * 60000
    checkTimer.interval = delayMs
    checkTimer.restart()
  }

  function applySettings(settings, initial) {
    watcherRetry.stop()
    Store.setSettings(settings)
    armCheckTimer(initial)
    restartWatcher = !!settings.watch_folder && ready && cliCompatible
    if (watchProc.running) {
      if (!restartWatcher || watchedFolder !== settings.appimages_dir) watchProc.running = false
      else restartWatcher = false
    } else if (restartWatcher) {
      startWatcher()
    }
  }

  function startWatcher() {
    if (watchProc.running) return
    restartWatcher = false
    watchedFolder = Store.data.settings.appimages_dir
    watchProc.inFlight = true
    watchProc.running = true
  }

  function reportErrors(report) {
    if (!report || !report.errors || !report.errors.length) return false
    Store.setError(strings.t("service.partial").arg(String(report.errors.length)).arg(String(report.errors[0])))
    return true
  }

  function initialize() {
    ready = false
    cliCompatible = false
    retryTimer.stop()
    refreshTimer.stop()
    checkTimer.stop()
    restartWatcher = false
    watcherRetry.stop()
    watchProc.inFlight = false
    watchProc.running = false
    if (!executableProbe.running && !statusProc.running) executableProbe.running = true
  }

  Process {
    id: executableProbe
    command: ["/usr/bin/test", "-x", root.capsuleBin]
    onExited: function(code) {
      if (code === 0) {
        if (!statusProc.running) {
          root.statusStdout = ""
          statusProc.inFlight = true
          statusProc.running = true
        }
      } else {
        Store.setCliMissing(true)
        if (!buildProc.running) {
          retryTimer.interval = 15000
          retryTimer.restart()
        }
      }
    }
  }

  // ---- Processes ----------------------------------------------------------

  Process {
    id: buildProc
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) {
        var t = String(line || "").trim()
        if (t) root.buildOutputTail = t
      }
    }
    stderr: SplitParser {
      onRead: function(line) {
        var t = String(line || "").trim()
        if (t) root.buildOutputTail = t
      }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        Store.setCliBuilding(false)
        Store.setError(strings.t("service.buildFailed").arg(root.buildOutputTail || "failed to start"))
        if (Store.data.cliMissing) {
          retryTimer.interval = 15000
          retryTimer.restart()
        }
      }
    }
    onExited: function(code) {
      inFlight = false
      Store.setCliBuilding(false)
      if (code === 0) {
        root.setAutoAttempt("")
        Store.setCliMissing(false)
        Store.setNotice(strings.t("service.built"))
        root.initialize()
      } else {
        Store.setError(strings.t("service.buildFailed").arg(root.buildOutputTail || ("exit " + String(code))))
        if (Store.data.cliMissing) {
          retryTimer.interval = 15000
          retryTimer.restart()
        }
      }
    }
  }

  Process {
    id: listProc
    property bool inFlight: false
    command: [root.capsuleBin, "--json", "list", "--all", "--summary"]
    stdout: SplitParser {
      onRead: function(line) { root.listStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        root.listStdout = ""
        root.repeatList = false
        root.handleCliStartFailure()
      }
    }
    onExited: function(code) {
      inFlight = false
      var env = Store.parseEnvelope(root.listStdout)
      root.listStdout = ""
      if (code === 0 && env.ok && env.data) {
        if (Array.isArray(env.data.items)) {
          var hadLastChecked = Store.data.lastCheckedAt !== ""
          Store.setItems(env.data.items, env.data)
          if (!hadLastChecked && Store.data.lastCheckedAt !== "") root.armCheckTimer(true)
          root.refreshSucceeded()
        } else if (Array.isArray(env.data)) {
          Store.setItems(env.data)
          root.refreshSucceeded()
        } else {
          root.retryRefresh(env.error)
        }
      } else root.retryRefresh(env.error)
      if (root.repeatList) {
        root.repeatList = false
        root.refreshList()
      }
    }
  }

  Process {
    id: statusProc
    property bool inFlight: false
    command: [root.capsuleBin, "--json", "status", "--brief"]
    stdout: SplitParser {
      onRead: function(line) { root.statusStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        root.statusStdout = ""
        root.ready = false
        root.cliCompatible = false
        Store.setCliMissing(true)
        Store.setError(strings.t("service.requireCli"))
        if (!buildProc.running) {
          retryTimer.interval = 15000
          retryTimer.restart()
        }
      }
    }
    onExited: function(code) {
      inFlight = false
      var env = Store.parseEnvelope(root.statusStdout)
      root.statusStdout = ""
      if (code !== 0 || !env.ok || !env.data || !Number.isInteger(env.data.total)) {
        root.retryRefresh(env.error)
        return
      }
      Store.setStatusMeta(env.data)
      if (root.cliIsOutdated(Store.data.cliVersion, Store.data.expectedVersion)) {
        root.cliCompatible = false
        root.ready = true
        root.refreshSucceeded()
        if (env.data.settings) root.applySettings(env.data.settings, true)
        else root.loadSettings()
        root.refreshList()
        var transition = Store.data.cliVersion + "->" + Store.data.expectedVersion
        if (!buildProc.running && String(Store.data.autoBuildAttemptedFor || "") !== transition) {
          root.setAutoAttempt(transition)
          root.buildAndInstallCli(true)
        }
        return
      }
      if (!env.data.settings) return root.retryRefresh(strings.t("service.failed"))
      root.cliCompatible = true
      root.refreshSucceeded()
      root.ready = true
      root.applySettings(env.data.settings, true)
      root.refreshList()
    }
  }

  Process {
    id: settingsProc
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) { root.settingsStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        root.settingsStdout = ""
        root.handleCliStartFailure()
      }
    }
    onExited: function(code) {
      inFlight = false
      var env = Store.parseEnvelope(root.settingsStdout)
      root.settingsStdout = ""
      if (code === 0 && env.ok && env.data) root.applySettings(env.data, false)
      else Store.setError(env.error || strings.t("service.failed"))
    }
  }

  Process {
    id: syncProc
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) { root.syncStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        Store.setSyncing(false)
        root.syncStdout = ""
        root.handleCliStartFailure()
      }
    }
    onExited: function(code) {
      inFlight = false
      Store.setSyncing(false)
      var env = Store.parseEnvelope(root.syncStdout)
      root.syncStdout = ""
      if (env.ok && env.data) {
        var added = env.data.added ? env.data.added.length : 0
        if (!root.reportErrors(env.data))
          Store.setNotice(strings.t("service.synced").arg(String(added)))
      } else Store.setError(env.error || strings.t("service.failed"))
      root.refreshList()
    }
  }

  Process {
    id: checkProc
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) { root.checkStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        Store.setChecking(false)
        root.checkWasAuto = false
        root.checkStdout = ""
        root.handleCliStartFailure()
      }
    }
    onExited: function(code) {
      inFlight = false
      Store.setChecking(false)
      var wasAuto = root.checkWasAuto
      root.checkWasAuto = false
      var env = Store.parseEnvelope(root.checkStdout)
      root.checkStdout = ""
      if (env.ok && Array.isArray(env.data)) {
        Store.setStatusMeta({ last_checked_at: new Date().toISOString() }, true)
        var checked = env.data.filter(function(r) { return r.status !== "no_source" && r.status !== "pinned" })
        var errors = checked.filter(function(r) { return r.status === "error" })
        var updates = checked.filter(function(r) { return r.status === "update_available" })
        var summary = strings.t("service.checked").arg(String(checked.length))
          .arg(String(updates.length)).arg(String(errors.length))
        var manual = updates.filter(function(r) { return r.version_differs })
        if (manual.length) summary += " · " + strings.t("service.manual").arg(String(manual.length))
        if (wasAuto && Store.data.settings && Store.data.settings.auto_update_verified && updates.length > 0) {
          var runningMap = {}
          var itemsArr = Store.data.items || []
          for (var ri = 0; ri < itemsArr.length; ri++) {
            if (itemsArr[ri] && itemsArr[ri].running) runningMap[itemsArr[ri].id] = true
          }
          var autoQueued = 0
          for (var ui = 0; ui < updates.length; ui++) {
            var u = updates[ui]
            if (!u.version_differs && !runningMap[u.app_id] &&
                typeof Store.isStrongVerification === "function" &&
                Store.isStrongVerification(u.verification)) {
              root.queueUpdate(u.app_id, false, "", true, true)
              autoQueued += 1
            }
          }
          if (autoQueued > 0) {
            summary += " · " + strings.t("service.autoUpdating").arg(String(autoQueued))
          }
        }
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
    property bool inFlight: false
    stderr: SplitParser {
      onRead: function(line) {
        var t = String(line || "").trim()
        if (t) root.updateStderrTail = t
      }
    }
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
              speedBps: ev.speed_bps || 0,
              etaSeconds: ev.eta_seconds !== undefined && ev.eta_seconds !== null ? ev.eta_seconds : -1,
              message: ev.message || ""
            })
          } else if (ev.event === "error" && ev.message) {
            if (!root.updateCancelled) {
              root.updateErrorSeen = true
              root.updateBatchError = ev.message
              Store.setError(ev.message)
            }
          } else if (ev.ok && ev.data) {
            if (ev.data.updated && ev.data.updated.length) {
              root.noBackup = ev.data.updated[0].backup_saved === false
            } else if (ev.data.skipped && ev.data.skipped.length) {
              root.updateSkipped = true
            }
          } else if (ev.ok === false && ev.error) {
            if (!root.updateCancelled) {
              root.updateErrorSeen = true
              root.updateBatchError = ev.error
              Store.setError(ev.error)
            }
          }
        } catch (e) {}
      }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        var failedId = root.currentUpdateId
        root.currentUpdateId = ""
        root.updateCancelled = false
        root.updateSkipped = false
        root.updateBatchError = ""
        if (failedId) Store.setJobProgress(failedId, null)
        while (root.updateQueue.length > 0) {
          var q = root.updateQueue.shift()
          if (q && q.id) Store.setJobProgress(q.id, null)
        }
        root.handleCliStartFailure()
      }
    }
    onExited: function(code) {
      inFlight = false
      var doneId = root.currentUpdateId
      var wasCancelled = root.updateCancelled
      var wasSkipped = root.updateSkipped
      root.currentUpdateId = ""
      root.updateCancelled = false
      root.updateSkipped = false
      Store.setJobProgress(doneId, null)
      if (wasCancelled) {
        Store.setNotice(strings.t("service.cancelled").arg(doneId))
      } else if (code === 0) {
        if (!wasSkipped) {
          if (typeof Store.setVerifySummary === "function") Store.setVerifySummary(null)
          if (root.updateBatchError === "") {
            Store.setNotice(strings.t(root.noBackup ? "service.noBackup" : "service.updated").arg(doneId))
          }
        }
      } else if (!root.updateErrorSeen) {
        var uerr = root.updateStderrTail || strings.t("service.failed")
        root.updateBatchError = uerr
        Store.setError(uerr)
      }
      if (root.updateQueue.length === 0) root.updateBatchError = ""
      root.refreshList()
      root.pumpUpdateQueue()
    }
  }

  Process {
    id: actionProc
    property bool inFlight: false
    property string pendingStdin: ""
    onStarted: {
      if (stdinEnabled) {
        write(pendingStdin)
        pendingStdin = ""
        stdinEnabled = false
      }
    }
    stdout: SplitParser {
      onRead: function(line) { root.actionStdout += line + "\n" }
    }
    stderr: SplitParser {
      onRead: function(line) {
        var t = String(line || "").trim()
        if (t) root.actionStderrTail = t
      }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        pendingStdin = ""
        stdinEnabled = false
        root.actionStdout = ""
        root.actionStderrTail = ""
        root.actionQueue = []
        root.actionBatchError = ""
        root.handleCliStartFailure()
      }
    }
    onExited: function(code) {
      inFlight = false
      var env = Store.parseEnvelope(root.actionStdout)
      var stderrTail = root.actionStderrTail
      root.actionStdout = ""
      root.actionStderrTail = ""
      if (code === 0 && env.ok) {
        var notice = ""
        if (root.actionKind === "rollback") {
          if (typeof Store.setVerifySummary === "function") Store.setVerifySummary(null)
          notice = strings.t("service.reverted").arg(root.actionLabel)
        } else if (root.actionKind === "remove") {
          if (typeof Store.setVerifySummary === "function") Store.setVerifySummary(null)
          var cleaned = env.data && env.data.cleaned_data
          notice = strings.t(cleaned ? "service.cleaned" : "service.removed").arg(root.actionLabel)
        } else if (root.actionKind === "doctor") {
          var issCount = env.data ? (env.data.issues_count || 0) : 0
          var fixCount = env.data ? (env.data.fixed_count || 0) : 0
          var remCount = env.data ? (env.data.unfixable_count || 0) : 0
          if (issCount === 0) notice = strings.t("service.healthy")
          else notice = strings.t("service.repaired").arg(String(fixCount)).arg(String(issCount)).arg(String(remCount))
        } else if (root.actionKind === "verify") {
          var fails = env.data ? (env.data.failures || 0) : 0
          var itemsArr = env.data && Array.isArray(env.data.items) ? env.data.items : []
          var total = itemsArr.length
          var signedCount = 0
          var failedIds = []
          for (var vi = 0; vi < itemsArr.length; vi++) {
            var vr = itemsArr[vi]
            if (vr.gpg_status === "valid" || vr.gpg_status === "embedded_trusted" || vr.gpg_status === "embedded_self_signed") {
              signedCount += 1
            }
            if (vr.status === "mismatch" || vr.status === "missing" || vr.status === "error" || vr.gpg_status === "embedded_invalid") {
              failedIds.push(vr.app_id || vr.name || "?")
            }
          }
          if (typeof Store.setVerifySummary === "function") {
            Store.setVerifySummary({
              total: total,
              failures: fails,
              signedCount: signedCount,
              failedApps: failedIds
            })
          }
          if (fails === 0) notice = strings.t("service.verifiedOk").arg(String(total))
          else Store.setError(strings.t("service.verifiedFail").arg(String(fails)).arg(String(total)))
        } else if (root.actionKind === "integrate") {
          if (typeof Store.setVerifySummary === "function") Store.setVerifySummary(null)
          notice = strings.t("service.integrated").arg(env.data && env.data.name ? env.data.name : root.actionLabel)
        }
        else if (root.actionKind === "save-source" || root.actionKind === "save-config") notice = strings.t("service.saved").arg(root.actionLabel)
        else if (root.actionKind === "detect-source") notice = strings.t("service.detected").arg(root.actionLabel)
        else if (root.actionKind === "save-settings") {
          if (env.data) root.applySettings(env.data, false)
          notice = strings.t("service.settings")
        } else if (root.actionKind === "cleanup-backups") {
          var freed = env.data ? Store.formatBytes(env.data.freed_bytes || 0) : "0 B"
          notice = strings.t("service.freed").arg(freed)
        } else if (root.actionKind === "export") {
          notice = strings.t("service.exported").arg(env.data && env.data.output ? env.data.output : root.actionLabel)
        } else if (root.actionKind === "import") {
          var rest = env.data && env.data.restored ? env.data.restored.length : 0
          root.loadSettings()
          if (root.reportErrors(env.data)) root.actionBatchError = Store.data.error
          else notice = strings.t("service.imported").arg(String(rest))
        } else if (root.actionKind === "set-icon") {
          notice = strings.t("service.icon").arg(root.actionLabel)
        } else if (root.actionKind === "reset-icon") {
          notice = strings.t("service.reset").arg(root.actionLabel)
        } else if (root.actionKind === "rename") {
          notice = strings.t("service.renamed").arg(env.data && env.data.name ? env.data.name : root.actionLabel)
        } else if (root.actionKind === "hide") {
          notice = strings.t("service.hidden").arg(root.actionLabel)
        } else if (root.actionKind === "unhide") {
          notice = strings.t("service.shown").arg(root.actionLabel)
        } else if (root.actionKind === "quit") notice = strings.t("service.stopped").arg(root.actionLabel)
        if (notice && root.actionBatchError === "") Store.setNotice(notice)
      } else if (env.error) {
        console.warn("Capsule action failed:", root.actionKind, env.error)
        root.actionBatchError = env.error
        Store.setError(env.error)
      } else if (code !== 0 || !env.ok) {
        var failMsg = stderrTail || strings.t("service.failed")
        console.warn("Capsule action exited:", root.actionKind, "code=", code, failMsg)
        root.actionBatchError = failMsg
        Store.setError(failMsg)
      }
      if (root.actionQueue.length > 0) {
        Qt.callLater(root.pumpActionQueue)
      } else {
        root.actionBatchError = ""
        root.refreshList()
      }
    }
  }

  Timer {
    id: watcherRetry
    interval: 3000
    onTriggered: {
      if (root.ready && root.cliCompatible && Store.data.settings.watch_folder && !watchProc.running) {
        interval = Math.min(interval * 2, 60000)
        root.startWatcher()
      }
    }
  }

  // Native Linux inotify watcher (`capsule sync --watch`)
  Process {
    id: watchProc
    property bool inFlight: false
    command: [root.capsuleBin, "--json", "sync", "--watch"]
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        if (root.ready && root.cliCompatible && Store.data.settings.watch_folder) {
          root.handleCliStartFailure(strings.t("service.watchFailed"))
        }
      }
    }
    onExited: function(code) {
      inFlight = false
      if (root.restartWatcher) root.startWatcher()
      else if (root.ready && root.cliCompatible && Store.data.settings.watch_folder) {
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
              root.reportErrors(ev)
              root.refreshList()
            } else {
              root.reportErrors(ev)
              root.refreshList()
            }
          }
        } catch (e) {}
      }
    }
  }

  Timer {
    id: checkTimer
    repeat: false
    onTriggered: root.checkUpdates("", true, true)
  }

  Timer {
    id: launchRefreshTimer
    interval: 1200
    repeat: false
    onTriggered: root.refreshList()
  }

  Component.onCompleted: {
    resetTransient()
    if (manifest && manifest.version) Store.setExpectedVersion(String(manifest.version))
    Store.registerService(root)
    initialize()
  }

  Component.onDestruction: {
    ready = false
    cliCompatible = false
    restartWatcher = false
    watchProc.inFlight = false
    watchProc.running = false
    buildProc.inFlight = false
    buildProc.running = false
    listProc.inFlight = false
    listProc.running = false
    statusProc.inFlight = false
    statusProc.running = false
    settingsProc.inFlight = false
    settingsProc.running = false
    syncProc.inFlight = false
    syncProc.running = false
    checkProc.inFlight = false
    checkProc.running = false
    updateProc.inFlight = false
    updateProc.running = false
    actionQueue = []
    actionBatchError = ""
    updateBatchError = ""
    actionProc.inFlight = false
    actionProc.running = false
    resetTransient()
    Store.unregisterService(root)
  }
}
