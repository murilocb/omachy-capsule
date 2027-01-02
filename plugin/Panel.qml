import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import Quickshell.Wayland
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

// Capsule AppImage manager panel for Omarchy 4.x.
// Hosted by BarWidget.qml inside Omarchy's native bar-anchored KeyboardPanel
// so it grows right out of the Capsule bar icon and morphs with sibling panels.
Panel {
  id: root
  moduleName: "io.github.murilocb.capsule"
  ipcTarget: "io.github.murilocb.capsule"
  manageIpc: false

  property var anchorItem: null
  property var hostWidget: null
  readonly property var barIdentity: hostWidget || root
  property var shell: null
  property var manifest: null
  onManifestChanged: {
    if (manifest && manifest.version) Store.setExpectedVersion(String(manifest.version))
  }
  property string omarchyPath: Quickshell.env("OMARCHY_PATH") || ""

  readonly property string homeDir: Quickshell.env("HOME") || ""
  readonly property string capsuleBin: homeDir + "/.local/bin/capsule"

  // Reactive snapshots mirrored from Store.js
  property var items: []
  property int itemsRevision: -1
  property bool refreshingItems: false
  property bool libraryLoaded: false
  property var activeJobs: ({})
  property int bulkUpdateCount: 0
  property int updateCount: 0
  property int runningCount: 0
  property int hiddenCount: 0
  property real appsTotalBytes: 0
  property int backupsCount: 0
  property real backupsTotalBytes: 0
  property string lastCheckedAt: ""
  property bool checking: false
  property bool syncing: false
  property bool cliMissing: false
  property bool cliBuilding: false
  property string cliVersion: ""
  property string expectedVersion: "0.9.4"
  property string noticeText: ""
  property string errorText: ""

  readonly property bool cliOutdated: !cliMissing && (typeof Store.isCliOutdated === "function"
    ? Store.isCliOutdated(cliVersion, expectedVersion)
    : (cliVersion !== "" && expectedVersion !== "" && cliVersion !== expectedVersion))

  // Navigation & interaction state (never named state/visible/enabled/width/opacity)
  property bool pinned: false
  property bool pickingFile: false
  property string activeView: "library" // "library" | "add" | "settings" | "review"
  property string inspectorTab: "overview" // "overview" | "config"
  property string filterQuery: ""
  property string activeFilter: "all"
  onActiveFilterChanged: selectedIndex = 0
  property string sortMode: "name"
  property int selectedIndex: 0
  property string selectedAppId: ""
  property string confirmRemoveId: ""
  property string versionsAppId: ""
  property string versionsRequestAppId: ""
  property string pendingVersionsAppId: ""
  property int versionsRequestSeq: 0
  property int activeVersionsSeq: 0
  property var versionsList: []
  property bool versionsLoading: false
  property string versionsStdout: ""

  // Add view state
  property string addSourceInput: ""
  property bool addInPlace: false
  property bool addAllowUnverified: false
  property var previewData: null
  property string previewStdout: ""
  property bool previewLoading: false
  property var verifySummary: null
  property int editorConflictReveal: 0

  // File picker process state
  property string pickStdout: ""
  property string pickTargetMode: "" // "add" | "icon" | "import"
  property string pickTargetAppId: ""
  property string pickTargetAppName: ""

  // Settings view form state
  property string setDir: ""
  property bool setAutoCheck: true
  property string setInterval: "360"
  property bool setNotify: true
  property bool setKeepBackup: true
  property bool setWatchFolder: true
  property bool setAutoUpdateVerified: true
  property bool setHasGithubToken: false
  property string setGithubToken: ""
  property bool setClearGithubToken: false
  property bool setHasGitlabToken: false
  property string setGitlabToken: ""
  property bool setClearGitlabToken: false

  // Per-app config editor form state
  property string editAppId: ""
  property string editDisplayName: ""
  property string editOrigCustomName: ""
  property string editKind: "github"
  property string editRepo: ""
  property string editUrl: ""
  property string editGlob: ""
  property string editTagPrefix: ""
  property bool editPrereleases: false
  property bool editAllowUnverified: false
  property bool editPinned: false
  property string editArgs: ""
  property string editEnvText: ""
  property string editWrapper: ""
  property string editWmClass: ""
  property string editHidpi: "auto"
  property string editWayland: "auto"
  property bool editGamemode: false
  property bool editMangohud: false
  property bool editSandbox: false
  property bool editSandboxNet: true
  property bool editSandboxStrictDev: false
  property string editSandboxPaths: ""
  property bool editPortableHome: false
  property bool editExtractAndRun: false
  property bool editAutostart: false
  property string editAutostartDelay: "0"

  property var unsubscribe: null
  property string fallbackListStdout: ""
  property string fallbackActionStdout: ""
  property string fallbackActionStderr: ""
  property string fallbackActionKind: ""
  property string fallbackActionLabel: ""

  readonly property color fg: Commons.Color.popups.text
  readonly property color fgDim: Util.alpha(Commons.Color.popups.text, 0.65)
  readonly property color fgFaint: Util.alpha(Commons.Color.popups.text, 0.45)
  readonly property color accentCol: Commons.Color.accent
  readonly property color warningCol: Commons.Color.warning
  readonly property color urgentCol: Commons.Color.urgent
  readonly property color okCol: Commons.Color.accent
  readonly property color borderHairline: Util.alpha(Commons.Color.popups.text, 0.12)
  readonly property color subtleFill: Util.alpha(Commons.Color.popups.text, 0.05)
  readonly property string fontFam: Style.font.family

  Commons.Translations {
    id: strings
    directory: Qt.resolvedUrl("i18n")
  }

  readonly property int favoritesCount: {
    var n = 0
    for (var i = 0; i < items.length; i++) if (items[i].favorite && !items[i].hidden) n += 1
    return n
  }

  readonly property int errorCount: {
    var n = 0
    for (var i = 0; i < items.length; i++) if (!items[i].hidden && items[i].update_source && items[i].update_source.last_error) n += 1
    return n
  }

  function cycleSortMode() {
    var order = ["name", "recent", "most_used", "size", "updated"]
    var idx = order.indexOf(sortMode)
    sortMode = order[(idx + 1) % order.length]
    selectedIndex = 0
  }

  readonly property var filteredItems: {
    var q = filterQuery.trim().toLowerCase()
    var f = activeFilter
    var out = []
    for (var i = 0; i < items.length; i++) {
      var it = items[i]
      if (f === "hidden") {
        if (!it.hidden) continue
      } else {
        if (it.hidden) continue
        if (f === "favorites" && !it.favorite) continue
        if (f === "running" && !it.running) continue
        if (f === "updates" && !it.update_available) continue
        if (f === "errors" && !(it.update_source && it.update_source.last_error)) continue
      }
      if (q) {
        var hay = ((it.name || "") + " " + (it.id || "") + " " + (it.categories || "")).toLowerCase()
        if (hay.indexOf(q) === -1) continue
      }
      out.push(it)
    }
    return typeof Store.sortItems === "function" ? Store.sortItems(out, sortMode) : out
  }

  readonly property var selectedApp: {
    if (filteredItems.length === 0) return null
    if (selectedIndex >= 0 && selectedIndex < filteredItems.length) return filteredItems[selectedIndex]
    return filteredItems[0]
  }

  readonly property var selectedJob: selectedApp ? (activeJobs[selectedApp.id] || null) : null
  readonly property string selectedReleaseUrl: selectedApp ? Store.releasePageUrl(selectedApp.update_source) : ""

  onSelectedAppChanged: {
    if (refreshingItems) return
    updateSelection()
  }

  function updateSelection() {
    confirmRemoveId = ""
    if (selectedApp) {
      if (selectedAppId !== selectedApp.id) {
        versionsAppId = ""
        versionsList = []
        pendingVersionsAppId = ""
        if (versionsProc.running) versionsProc.running = false
        versionsLoading = false
      }
      selectedAppId = selectedApp.id
      if (inspectorTab === "config" && editAppId !== selectedApp.id) {
        loadConfigFormFor(selectedApp)
      }
    }
  }

  function dismissIfUnpinned() {
    if (!root.pinned) root.close()
  }

  function shortPath(p) {
    var s = String(p || "")
    if (homeDir !== "" && s.indexOf(homeDir + "/") === 0) {
      return "~" + s.slice(homeDir.length)
    }
    return s
  }

  function launchProfileSummary(item) {
    if (!item || !item.launch_profile) return strings.t("inspector.defaultProfile")
    var p = item.launch_profile
    var parts = []
    if (p.custom_wrapper && p.custom_wrapper.trim() !== "") parts.push("wrapper: " + p.custom_wrapper.split("/").pop())
    if (p.args && p.args.trim() !== "") parts.push(p.args.trim())
    if (p.gamemode) parts.push("GameMode")
    if (p.mangohud) parts.push("MangoHud")
    if (p.sandbox) {
      var sb = "Sandbox"
      if (p.sandbox_net === false) sb += ":NoNet"
      if (p.sandbox_strict_dev) sb += ":Strict"
      parts.push(sb)
    }
    if (p.portable_home) parts.push("Portable")
    if (p.extract_and_run) parts.push("Extract&Run")
    if (p.custom_wm_class && p.custom_wm_class.trim() !== "") parts.push("WM:" + p.custom_wm_class.trim())
    if (p.autostart) parts.push(p.autostart_delay > 0 ? ("Autostart +" + p.autostart_delay + "s") : "Autostart")
    if (p.wayland_hint && p.wayland_hint !== "auto") parts.push(p.wayland_hint)
    if (p.hidpi_scale && p.hidpi_scale !== "auto") parts.push("HiDPI:" + p.hidpi_scale)
    var envStr = Store.formatEnvMap(p.env)
    if (envStr !== "") parts.push("env")
    return parts.length > 0 ? parts.join(" · ") : strings.t("inspector.defaultProfile")
  }

  function restoreSelectionById() {
    if (filteredItems.length === 0) {
      selectedIndex = 0
      return
    }
    if (selectedAppId !== "") {
      for (var i = 0; i < filteredItems.length; i++) {
        if (filteredItems[i].id === selectedAppId) {
          selectedIndex = i
          return
        }
      }
    }
    if (selectedIndex >= filteredItems.length) {
      selectedIndex = Math.max(0, filteredItems.length - 1)
    }
  }

  function canPreviewInput(raw) {
    if (typeof Store.canPreview === "function") return Store.canPreview(raw)
    var input = String(raw || "").trim()
    if (!/^https?:\/\//i.test(input)) return input.length > 0
    if (/\.(appimage|zsync)(?:[?#]|$)/i.test(input)) return false
    if (/\/releases\/download(?:\/|$)/i.test(input)) return false
    if (/^https:\/\/(?:www\.)?gitlab\.com\/[\w.-]+(?:\/[\w.-]+){1,7}(?:\/-\/releases(?:\/[^/?#]+)?)?\/?(?:[?#].*)?$/i.test(input)) return true
    return /^https:\/\/(?:(?:www\.)?github\.com|codeberg\.org)\/[\w.-]+\/[\w.-]+(?:\/releases(?:\/(?:latest|tag\/[^/?#]+))?)?\/?(?:[?#].*)?$/i.test(input)
  }

  function syncFromStore(force) {
    if (!force && !root.opened) return
    var rev = typeof Store.data.itemsRevision === "number" ? Store.data.itemsRevision : Store.data.revision
    if (itemsRevision !== rev) {
      itemsRevision = rev
      libraryLoaded = typeof Store.data.itemsRevision === "number" ? rev > 0 : true
      refreshingItems = true
      items = Store.data.items
      restoreSelectionById()
      refreshingItems = false
      updateSelection()
    }
    activeJobs = Store.data.activeJobs || {}
    bulkUpdateCount = Store.data.bulkUpdateCount || 0
    updateCount = Store.data.updateCount || 0
    runningCount = Store.data.runningCount || 0
    hiddenCount = Store.data.hiddenCount || 0
    appsTotalBytes = Store.data.appsTotalBytes || 0
    backupsCount = Store.data.backupsCount || 0
    backupsTotalBytes = Store.data.backupsTotalBytes || 0
    lastCheckedAt = Store.data.lastCheckedAt || ""
    checking = !!Store.data.checking
    syncing = !!Store.data.syncing
    cliMissing = !!Store.data.cliMissing
    cliBuilding = !!Store.data.cliBuilding
    cliVersion = Store.data.cliVersion || ""
    expectedVersion = Store.data.expectedVersion || "0.9.4"
    verifySummary = Store.data.verifySummary || null
    if (noticeText !== Store.data.notice) {
      noticeText = Store.data.notice || ""
      if (noticeText) noticeClearTimer.restart()
      else noticeClearTimer.stop()
    }
    errorText = Store.data.error || ""
  }

  function loadSettingsForm() {
    var s = Store.data.settings || {}
    setDir = s.appimages_dir || (homeDir + "/AppImages")
    setAutoCheck = s.auto_check_enabled !== false
    setInterval = String(s.check_interval_minutes || 360)
    setNotify = s.notify_updates !== false
    setKeepBackup = s.keep_backup !== false
    setWatchFolder = s.watch_folder !== false
    setAutoUpdateVerified = s.auto_update_verified !== false
    setHasGithubToken = !!s.has_github_token
    setGithubToken = ""
    setClearGithubToken = false
    setHasGitlabToken = !!s.has_gitlab_token
    setGitlabToken = ""
    setClearGitlabToken = false
  }

  function loadConfigFormFor(item) {
    if (!item) return
    editAppId = item.id
    editDisplayName = item.custom_name ? String(item.custom_name) : ""
    editOrigCustomName = editDisplayName
    var src = item.update_source || null
    editKind = src && src.kind ? src.kind : "github"
    editRepo = src && src.repo ? src.repo : ""
    editUrl = src && src.url ? src.url : ""
    editGlob = src && src.filename_glob ? src.filename_glob : ""
    editTagPrefix = src && src.tag_prefix ? src.tag_prefix : ""
    editPrereleases = src ? !!src.allow_prereleases : false
    editAllowUnverified = src ? !!src.allow_unverified : false
    editPinned = src ? !!src.pinned : false

    var prof = item.launch_profile || {}
    editArgs = prof.args || ""
    editEnvText = Store.formatEnvMap(prof.env)
    editWrapper = prof.custom_wrapper || ""
    editWmClass = prof.custom_wm_class || ""
    editHidpi = prof.hidpi_scale || "auto"
    editWayland = prof.wayland_hint || "auto"
    editGamemode = !!prof.gamemode
    editMangohud = !!prof.mangohud
    editSandbox = !!prof.sandbox
    editSandboxNet = prof.sandbox_net !== false
    editSandboxStrictDev = !!prof.sandbox_strict_dev
    editSandboxPaths = prof.sandbox_extra_paths || ""
    editPortableHome = !!prof.portable_home
    editExtractAndRun = !!prof.extract_and_run
    editAutostart = !!prof.autostart
    editAutostartDelay = String(prof.autostart_delay || 0)
  }

  function service() { return Store.service() }
  function reportError(msg) { Store.setError(msg) }

  function handleCliStartFailure(msg) {
    Store.setCliMissing(true)
    Store.setError(msg || strings.t("service.requireCli"))
    var svc = Store.service()
    if (svc) svc.initialize()
  }

  function runFallbackAction(kind, label, cmd) {
    if (cliMissing) return Store.setError(strings.t("service.requireCli"))
    if (fallbackActionProc.running) return
    console.warn("Capsule: service unavailable, running fallback action:", kind)
    fallbackActionKind = kind
    fallbackActionLabel = label
    fallbackActionStdout = ""
    fallbackActionStderr = ""
    fallbackActionProc.inFlight = true
    fallbackActionProc.exec(cmd)
  }

  function cleanupBackups() {
    var svc = Store.service()
    if (svc) svc.cleanupBackups()
    else runFallbackAction("cleanup-backups", "backups", [capsuleBin, "--json", "cleanup-backups"])
  }

  function runDoctor(fix, refreshIcons) {
    var svc = Store.service()
    if (svc) svc.runDoctor(fix, refreshIcons)
    else {
      var args = [capsuleBin, "--json", "doctor"]
      if (fix) args.push("--fix")
      if (refreshIcons) args.push("--refresh-icons")
      runFallbackAction("doctor", "library", args)
    }
  }

  function removeApp(appId, appName, moveToTrash, dataDirs) {
    var svc = Store.service()
    if (svc) svc.removeApp(appId, appName, moveToTrash, dataDirs)
    else {
      var cleanDirs = []
      if (dataDirs && typeof dataDirs.length === "number") {
        for (var i = 0; i < dataDirs.length; i++) {
          var p = String(dataDirs[i] || "").trim()
          if (p) cleanDirs.push(p)
        }
      }
      if (cleanDirs.length > 0 && cliOutdated) return Store.setError(strings.t("service.requireCli"))
      var args = [capsuleBin, "--json", "remove", appId]
      if (moveToTrash) args.push("--trash")
      for (var j = 0; j < cleanDirs.length; j++) args.push("--data-dir", cleanDirs[j])
      runFallbackAction("remove", appName || appId, args)
    }
  }

  function saveEditor(item) {
    var svc = Store.service()
    if (!item) return
    if (!svc) {
      console.warn("Capsule: service unavailable for saveEditor")
      return Store.setError(strings.t("service.requireCli"))
    }
    if (editSandbox && editWrapper.trim()) {
      editorConflictReveal += 1
      return Store.setError(strings.t("editor.conflict"))
    }
    if (editSandbox && editPortableHome) {
      editorConflictReveal += 1
      return Store.setError(strings.t("editor.portableConflict"))
    }
    if (!Store.parseEnvText(editEnvText)) return Store.setError(strings.t("editor.badEnv"))
    var trimmedName = editDisplayName.trim()
    if (trimmedName !== editOrigCustomName) {
      svc.renameApp(item.id, trimmedName)
    }
    var usesRepo = editKind === "github" || editKind === "gitlab" || editKind === "codeberg" || editKind === "forgejo"
    var usesUrl = editKind === "zsync" || editKind === "static" || editKind === "electron-yml" || editKind === "gitlab" || editKind === "forgejo"
    var nextRepo = usesRepo ? editRepo.trim() : ""
    var nextUrl = usesUrl ? editUrl.trim() : ""
    if (nextRepo !== "" || nextUrl !== "") {
      svc.saveSource(item.id, item.name, {
        kind: editKind,
        repo: nextRepo,
        url: nextUrl,
        glob: editGlob.trim(),
        tagPrefix: editTagPrefix.trim(),
        prereleases: editPrereleases,
        allowUnverified: editAllowUnverified,
        pinned: editPinned
      })
    }
    svc.saveConfig(item.id, item.name, {
      args: editArgs.trim(),
      envText: editEnvText.trim(),
      wrapper: editWrapper.trim(),
      wmClass: editWmClass.trim(),
      hidpi: editHidpi.trim() || "auto",
      wayland: editWayland.trim() || "auto",
      gamemode: editGamemode,
      mangohud: editMangohud,
      sandbox: editSandbox,
      sandboxNet: editSandboxNet,
      sandboxStrictDev: editSandboxStrictDev,
      sandboxPaths: editSandboxPaths.trim(),
      portableHome: editPortableHome,
      extractAndRun: editExtractAndRun,
      autostart: editAutostart,
      autostartDelay: editAutostartDelay.trim()
    })
    inspectorTab = "overview"
  }

  function armRemoval() { confirmResetTimer.restart() }

  function reviewCleanup(app) {
    if (app) review.begin("cleanup", app.id, app.name || app.id)
  }

  function restoreViewFocus(viewName) {
    var targetView = viewName || activeView
    Qt.callLater(function() {
      if (cliMissing) { contentRoot.forceActiveFocus(); return }
      if (targetView === "add") {
        if (addView.sourceInput) addView.sourceInput.forceActiveFocus()
        else contentRoot.forceActiveFocus()
      } else if (targetView === "library") {
        if (items.length > 0 && libraryView.searchInput) libraryView.searchInput.forceActiveFocus()
        else contentRoot.forceActiveFocus()
      } else {
        contentRoot.forceActiveFocus()
      }
    })
  }

  onInspectorTabChanged: {
    if (inspectorTab === "overview" && activeView === "library") restoreViewFocus("library")
  }

  function openView(viewName) {
    activeView = viewName
    if (viewName === "settings") {
      loadSettingsForm()
    }
    restoreViewFocus(viewName)
  }

  function dismissVerifySummary() {
    if (typeof Store.setVerifySummary === "function") Store.setVerifySummary(null)
  }

  function open(payloadJson) {
    syncFromStore(true)
    if (payloadJson && typeof payloadJson === "string" && payloadJson.length > 0) {
      try {
        var payload = JSON.parse(payloadJson)
        if (payload && payload.dropPath) {
          activeView = "add"
          addSourceInput = String(payload.dropPath)
          previewData = null
          runPreview(addSourceInput)
        }
      } catch (e) {}
    }
    controller.show()
  }

  function requestRefresh() {
    var svc = Store.service()
    if (svc) {
      svc.refreshList()
    } else if (!fallbackListProc.running) {
      fallbackListStdout = ""
      fallbackListProc.command = [capsuleBin, "--json", "list", "--all", "--summary"]
      fallbackListProc.inFlight = true
      fallbackListProc.running = true
    }
  }

  // Temporarily hide the Overlay panel while zenity/kdialog runs so the native
  // file picker opens cleanly IN FRONT with full keyboard/mouse focus, then
  // seamlessly restore Capsule on the exact screen once the user picks/cancels.
  function startFilePick(mode, appId, appName) {
    if (pickProc.running) return
    pickStdout = ""
    pickTargetMode = mode
    pickTargetAppId = appId || ""
    pickTargetAppName = appName || ""
    pickingFile = true
    var kind = mode === "dir" ? "dir" : (mode === "icon" ? "icon" : (mode === "import" ? "json" : "appimage"))
    pickProc.command = [capsuleBin, "--json", "pick-file", "--kind", kind]
    pickProc.inFlight = true
    pickProc.running = true
  }

  property string previewTarget: ""
  property string pendingPreview: ""

  onAddSourceInputChanged: {
    addAllowUnverified = false
    previewData = null
    pendingPreview = ""
  }

  function runPreview(pathOrUrl) {
    var trimmed = String(pathOrUrl || "").trim()
    if (cliMissing || cliOutdated || !canPreviewInput(trimmed)) return
    if (previewLoading) {
      pendingPreview = trimmed
      return
    }
    previewTarget = trimmed
    previewStdout = ""
    previewLoading = true
    previewProc.command = [capsuleBin, "--json", "preview", trimmed]
    previewProc.inFlight = true
    previewProc.running = true
  }

  function loadVersions(appId) {
    if (cliMissing || cliOutdated || !appId) return
    var idStr = String(appId)
    versionsRequestSeq += 1
    versionsAppId = idStr
    versionsList = []
    versionsStdout = ""
    versionsLoading = true
    if (versionsProc.running) {
      pendingVersionsAppId = idStr
      versionsProc.running = false
      return
    }
    activeVersionsSeq = versionsRequestSeq
    versionsRequestAppId = idStr
    pendingVersionsAppId = ""
    versionsProc.command = [capsuleBin, "--json", "versions", idStr, "--limit", "15"]
    versionsProc.inFlight = true
    versionsProc.running = true
  }

  onOpenedChanged: {
    if (opened) {
      pickingFile = false
      syncFromStore(true)
      if (noticeText) noticeClearTimer.restart()
      requestRefresh()
      confirmRemoveId = ""
      restoreViewFocus(activeView)
    } else {
      pickingFile = false
      confirmRemoveId = ""
      noticeClearTimer.stop()
    }
  }

  Process {
    id: pickProc
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) { root.pickStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        root.pickingFile = false
        root.pickStdout = ""
        if (root.opened) root.restoreViewFocus(root.activeView)
        root.handleCliStartFailure(strings.t("service.requireCli"))
      }
    }
    onExited: function(code) {
      inFlight = false
      root.pickingFile = false
      if (root.opened) root.restoreViewFocus(root.activeView)
      var env = Store.parseEnvelope(root.pickStdout)
      root.pickStdout = ""
      if (code !== 0) {
        if (env.error) Store.setError(env.error)
        return
      }
      if (!env.ok || !env.data || !env.data.path) return
      var chosen = String(env.data.path)
      if (root.pickTargetMode === "add") {
        root.activeView = "add"
        root.addSourceInput = chosen
        root.runPreview(chosen)
      } else if (root.pickTargetMode === "icon" && root.pickTargetAppId !== "") {
        var svc = Store.service()
        if (svc) svc.setCustomIcon(root.pickTargetAppId, root.pickTargetAppName, chosen)
      } else if (root.pickTargetMode === "import") {
        review.begin("import", chosen, chosen)
      } else if (root.pickTargetMode === "dir") {
        root.setDir = chosen
        root.activeView = "settings"
      }
    }
  }

  Process {
    id: previewProc
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) { root.previewStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        root.previewLoading = false
        root.pendingPreview = ""
        root.previewData = null
        root.previewStdout = ""
        root.handleCliStartFailure(strings.t("service.requireCli"))
      }
    }
    onExited: function(code) {
      inFlight = false
      root.previewLoading = false
      if (root.pendingPreview) {
        var next = root.pendingPreview
        root.pendingPreview = ""
        root.runPreview(next)
        return
      }
      if (root.previewTarget !== root.addSourceInput.trim() || root.activeView !== "add") return
      var env = Store.parseEnvelope(root.previewStdout)
      if (code === 0 && env.ok && env.data) {
        root.previewData = env.data
      } else {
        root.previewData = null
        Store.setError(env.error || strings.t("integrate.failed"))
      }
    }
  }

  Process {
    id: versionsProc
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) { root.versionsStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        root.versionsLoading = false
        root.pendingVersionsAppId = ""
        root.versionsList = []
        root.versionsStdout = ""
        root.handleCliStartFailure(strings.t("service.requireCli"))
      }
    }
    onExited: function(code) {
      inFlight = false
      var pending = root.pendingVersionsAppId
      var stale = root.activeVersionsSeq !== root.versionsRequestSeq || root.versionsAppId !== root.versionsRequestAppId
      var env = Store.parseEnvelope(root.versionsStdout)
      root.versionsStdout = ""
      if (pending !== "") {
        root.pendingVersionsAppId = ""
        root.activeVersionsSeq = root.versionsRequestSeq
        root.versionsRequestAppId = pending
        versionsProc.command = [root.capsuleBin, "--json", "versions", pending, "--limit", "15"]
        versionsProc.inFlight = true
        versionsProc.running = true
        return
      }
      root.versionsLoading = false
      if (stale) return
      if (code === 0 && env.ok && Array.isArray(env.data)) {
        root.versionsList = env.data
      } else {
        root.versionsList = []
        Store.setError(env.error || strings.t("editor.versionsFailed"))
      }
    }
  }

  Process {
    id: fallbackListProc
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) { root.fallbackListStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        root.fallbackListStdout = ""
        Store.setCliMissing(true)
      }
    }
    onExited: function(code) {
      inFlight = false
      if (code === 127) {
        Store.setCliMissing(true)
        return
      }
      var env = Store.parseEnvelope(root.fallbackListStdout)
      if (code === 0 && env.ok && env.data) {
        if (Array.isArray(env.data.items)) Store.setItems(env.data.items, env.data)
        else if (Array.isArray(env.data)) Store.setItems(env.data)
      }
    }
  }

  Process {
    id: fallbackActionProc
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) { root.fallbackActionStdout += line + "\n" }
    }
    stderr: SplitParser {
      onRead: function(line) {
        var t = String(line || "").trim()
        if (t) root.fallbackActionStderr = t
      }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        root.fallbackActionStdout = ""
        root.fallbackActionStderr = ""
        root.handleCliStartFailure(strings.t("service.requireCli"))
      }
    }
    onExited: function(code) {
      inFlight = false
      var env = Store.parseEnvelope(root.fallbackActionStdout)
      var stderrTail = root.fallbackActionStderr
      root.fallbackActionStdout = ""
      root.fallbackActionStderr = ""
      if (code === 0 && env.ok) {
        if (root.fallbackActionKind === "cleanup-backups") {
          var freed = env.data ? Store.formatBytes(env.data.freed_bytes || 0) : "0 B"
          Store.setNotice(strings.t("service.freed").arg(freed))
        } else if (root.fallbackActionKind === "remove") {
          var cleaned = env.data && env.data.cleaned_data
          Store.setNotice(strings.t(cleaned ? "service.cleaned" : "service.removed").arg(root.fallbackActionLabel))
        } else if (root.fallbackActionKind === "doctor") {
          var issCount = env.data ? (env.data.issues_count || 0) : 0
          var fixCount = env.data ? (env.data.fixed_count || 0) : 0
          var remCount = env.data ? (env.data.unfixable_count || 0) : 0
          if (issCount === 0) Store.setNotice(strings.t("service.healthy"))
          else Store.setNotice(strings.t("service.repaired").arg(String(fixCount)).arg(String(issCount)).arg(String(remCount)))
        }
      } else if (env.error) {
        Store.setError(env.error)
      } else {
        Store.setError(stderrTail || strings.t("service.failed"))
      }
      root.requestRefresh()
    }
  }

  Timer {
    id: noticeClearTimer
    interval: 4500
    repeat: false
    onTriggered: {
      if (typeof Store.clearNotice === "function") Store.clearNotice()
      else if (!Store.data.error) Store.clearMessages()
    }
  }

  Timer {
    id: confirmResetTimer
    interval: 4000
    repeat: false
    onTriggered: {
      root.confirmRemoveId = ""
    }
  }

  KeyboardPanel {
    id: panel
    anchorItem: root.anchorItem
    owner: root.barIdentity
    bar: root.bar
    open: root.opened && !root.pickingFile
    yielding: root.pinned
    WlrLayershell.keyboardFocus: open
      ? ((root.pinned || focusPrimed) ? WlrKeyboardFocus.OnDemand : WlrKeyboardFocus.Exclusive)
      : WlrKeyboardFocus.None
    centerOnBar: false
    padding: Style.spacing.panelPadding
    focusTarget: root.cliMissing
      ? contentRoot
      : (root.activeView === "add"
        ? addView.sourceInput
        : (root.activeView === "library" && root.items.length > 0 ? libraryView.searchInput : contentRoot))
    contentWidth: panel.fittedContentWidth(Style.space(780))
    contentHeight: panel.fittedContentHeight(Style.space(550))

    Item {
      id: contentRoot
      anchors.fill: parent
      clip: true
      focus: true

      DropArea {
        anchors.fill: parent
        onEntered: function(drag) {
          drag.accepted = Store.parseDropUrls(drag.urls) !== ""
        }
        onDropped: function(drop) {
          var p = Store.parseDropUrls(drop.urls)
          if (p) {
            root.activeView = "add"
            root.addSourceInput = p
            root.previewData = null
            root.runPreview(p)
          }
        }
      }

      Keys.onPressed: function(ev) {
        if (root.cliMissing) return
        if (ev.modifiers & Qt.ControlModifier) {
          if (ev.key === Qt.Key_F) {
            root.openView("library")
            if (root.items.length > 0 && libraryView.searchInput) libraryView.searchInput.selectAll()
            ev.accepted = true
            return
          }
          if (ev.key === Qt.Key_N) { root.openView("add"); ev.accepted = true; return }
          if (ev.key === Qt.Key_Comma) { root.openView("settings"); ev.accepted = true; return }
          if (ev.key === Qt.Key_R) {
            var svc = Store.service()
            if (svc) svc.checkUpdates("", false)
            ev.accepted = true
            return
          }
          if (ev.key === Qt.Key_E && root.activeView === "library" && root.selectedApp) {
            if (root.inspectorTab === "config") {
              root.inspectorTab = "overview"
            } else {
              root.loadConfigFormFor(root.selectedApp)
              root.inspectorTab = "config"
            }
            ev.accepted = true
            return
          }
          if (ev.key === Qt.Key_U) {
            var usvc = Store.service()
            if (usvc) {
              if ((ev.modifiers & Qt.ShiftModifier) !== 0) {
                if (root.bulkUpdateCount > 0) usvc.updateAll()
              } else if (root.activeView === "library" && root.selectedApp && root.selectedApp.update_available && !root.selectedJob) {
                usvc.queueUpdate(root.selectedApp.id, false)
              }
            }
            ev.accepted = true
            return
          }
          if (ev.key === Qt.Key_S && root.activeView === "library" && root.inspectorTab === "config" && root.selectedApp) {
            root.saveEditor(root.selectedApp)
            ev.accepted = true
            return
          }
          if (ev.key === Qt.Key_1) { root.openView("library"); ev.accepted = true; return }
          if (ev.key === Qt.Key_2) { root.openView("add"); ev.accepted = true; return }
          if (ev.key === Qt.Key_3) { root.openView("settings"); ev.accepted = true; return }
          return
        }
        if (root.activeView === "library" && root.inspectorTab === "overview" && root.filteredItems.length > 0) {
          if (ev.key === Qt.Key_Down) {
            root.selectedIndex = Math.min(root.filteredItems.length - 1, root.selectedIndex + 1)
            libraryView.ensureSelectedVisible()
            ev.accepted = true
          } else if (ev.key === Qt.Key_Up) {
            root.selectedIndex = Math.max(0, root.selectedIndex - 1)
            libraryView.ensureSelectedVisible()
            ev.accepted = true
          } else if (ev.key === Qt.Key_PageDown || ev.key === Qt.Key_PageUp) {
            var lDelta = ev.key === Qt.Key_PageDown ? libraryView.listPageSize : -libraryView.listPageSize
            root.selectedIndex = Math.max(0, Math.min(root.filteredItems.length - 1, root.selectedIndex + lDelta))
            libraryView.ensureSelectedVisible()
            ev.accepted = true
          } else if (ev.key === Qt.Key_Return || ev.key === Qt.Key_Enter) {
            if (root.selectedApp && root.selectedApp.file_exists !== false) {
              var lsvc = Store.service()
              if (lsvc) lsvc.launchApp(root.selectedApp.id, (ev.modifiers & Qt.ShiftModifier) !== 0)
              root.dismissIfUnpinned()
            }
            ev.accepted = true
          }
        }
      }

      Keys.onEscapePressed: {
        if (root.activeView !== "library") {
          root.openView("library")
        } else if (root.inspectorTab === "config") {
          root.inspectorTab = "overview"
        } else if (root.filterQuery !== "") {
          root.filterQuery = ""
        } else if (root.activeFilter !== "all") {
          root.activeFilter = "all"
        } else {
          root.close()
        }
      }

      ColumnLayout {
        id: mainColumn
        anchors.fill: parent
        spacing: Style.space(10)

        // ==== TOP NAVIGATION BAR ===========================================
        RowLayout {
          Layout.fillWidth: true
          spacing: Style.space(8)

          // Brand + count
          RowLayout {
            spacing: Style.space(6)
            Text {
              text: "\uf487"
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.icon * 1.15
              color: root.accentCol
            }
            Text {
              text: strings.t("plugin.title")
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.title
              font.weight: Font.DemiBold
              color: root.fg
            }
            Rectangle {
              visible: root.items.length > 0
              radius: Style.cornerRadius
              color: root.subtleFill
              border.width: 1
              border.color: root.borderHairline
              implicitWidth: countLbl.implicitWidth + Style.space(10)
              implicitHeight: countLbl.implicitHeight + Style.space(4)
              Text {
                id: countLbl
                anchors.centerIn: parent
                text: String(root.items.length)
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.caption
                color: root.fgDim
              }
            }
          }

          // Primary View Tabs (Library / Add / Settings)
          RowLayout {
            visible: !root.cliMissing
            Layout.leftMargin: Style.space(8)
            spacing: Style.space(4)

            Button {
              iconText: "󰀻"
              iconSize: Style.font.bodySmall
              text: strings.t("nav.library")
              fontSize: Style.font.bodySmall
              horizontalPadding: Style.space(9)
              verticalPadding: Style.space(5)
              bordered: true
              selected: root.activeView === "library"
              foreground: root.activeView === "library" ? root.accentCol : root.fg
              accent: root.accentCol
              onClicked: root.openView("library")
            }

            Button {
              iconText: "󰐕"
              iconSize: Style.font.bodySmall
              text: strings.t("nav.add")
              fontSize: Style.font.bodySmall
              horizontalPadding: Style.space(9)
              verticalPadding: Style.space(5)
              bordered: true
              selected: root.activeView === "add"
              foreground: root.activeView === "add" ? root.accentCol : root.fg
              accent: root.accentCol
              onClicked: root.openView("add")
            }

            Button {
              iconText: "󰒓"
              iconSize: Style.font.bodySmall
              text: strings.t("nav.settings")
              fontSize: Style.font.bodySmall
              horizontalPadding: Style.space(9)
              verticalPadding: Style.space(5)
              bordered: true
              selected: root.activeView === "settings"
              foreground: root.activeView === "settings" ? root.accentCol : root.fg
              accent: root.accentCol
              onClicked: root.openView("settings")
            }
          }

          Item { Layout.fillWidth: true }

          // Update-All button when updates exist
          Button {
            visible: !root.cliMissing && root.bulkUpdateCount > 0
            iconText: "󰇚"
            iconSize: Style.font.bodySmall
            text: strings.t("panel.updateAll").arg(String(root.bulkUpdateCount))
            fontSize: Style.font.caption
            horizontalPadding: Style.space(9)
            verticalPadding: Style.space(4)
            foreground: root.warningCol
            accent: root.warningCol
            bordered: true
            onClicked: {
              var svc = Store.service()
              if (svc) svc.updateAll()
            }
          }

          // Compact utility icon buttons
          PanelActionButton {
            iconText: "󰑐"
            tooltipText: strings.t("panel.sync")
            foreground: root.syncing ? root.accentCol : root.fg
            hoverColor: root.accentCol
            enabled: !root.syncing && !root.cliMissing
            onClicked: {
              var svc = Store.service()
              if (svc) svc.syncFolder()
            }
          }

          PanelActionButton {
            iconText: "󰔪"
            tooltipText: root.checking ? strings.t("panel.checking") : strings.t("panel.checkUpdates")
            foreground: root.checking ? root.accentCol : (root.updateCount > 0 ? root.warningCol : root.fg)
            hoverColor: root.accentCol
            enabled: !root.checking && !root.cliMissing
            onClicked: {
              var svc = Store.service()
              if (svc) svc.checkUpdates("", false)
            }
          }

          PanelActionButton {
            iconText: root.pinned ? "󰐃" : "󰐄"
            tooltipText: root.pinned ? strings.t("panel.unpin") : strings.t("panel.pin")
            foreground: root.pinned ? root.accentCol : root.fg
            hoverColor: root.accentCol
            onClicked: root.pinned = !root.pinned
          }

          PanelActionButton {
            iconText: "󰅖"
            tooltipText: strings.t("panel.close")
            foreground: root.fg
            hoverColor: root.urgentCol
            onClicked: root.close()
          }
        }

        // ==== OUTDATED CLI BANNER ==========================================
        Rectangle {
          Layout.fillWidth: true
          visible: root.cliOutdated
          implicitHeight: outdatedRow.implicitHeight + Style.space(10)
          radius: Style.cornerRadius
          color: Util.alpha(root.accentCol, 0.14)
          border.width: 1
          border.color: Util.alpha(root.accentCol, 0.45)

          RowLayout {
            id: outdatedRow
            anchors.fill: parent
            anchors.margins: Style.space(6)
            spacing: Style.space(8)

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              text: strings.t(root.cliBuilding ? "panel.updatingBinaryHint" : "panel.outdatedBinaryHint")
                .arg(root.cliVersion).arg(root.expectedVersion)
              textFormat: Text.PlainText
              wrapMode: Text.WordWrap
              font.family: root.fontFam
              font.pixelSize: Style.font.bodySmall
              color: root.fg
            }

            Button {
              text: root.cliBuilding ? strings.t("panel.buildingCli") : strings.t("panel.rebuildCli")
              fontSize: Style.font.bodySmall
              bordered: true
              accent: root.accentCol
              enabled: !root.cliBuilding
              onClicked: {
                var svc = Store.service()
                if (svc) svc.buildAndInstallCli()
              }
            }
          }
        }

        // ==== NOTICE / ERROR TOAST BANNER ==================================
        Rectangle {
          Layout.fillWidth: true
          visible: root.noticeText !== "" || root.errorText !== ""
          implicitHeight: bannerRow.implicitHeight + Style.space(10)
          radius: Style.cornerRadius
          color: root.errorText !== ""
            ? Util.alpha(root.urgentCol, 0.16)
            : Util.alpha(root.accentCol, 0.14)
          border.width: 1
          border.color: root.errorText !== ""
            ? Util.alpha(root.urgentCol, 0.45)
            : Util.alpha(root.accentCol, 0.4)

          RowLayout {
            id: bannerRow
            anchors.fill: parent
            anchors.margins: Style.space(6)
            spacing: Style.space(6)

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              text: root.errorText !== "" ? root.errorText : root.noticeText
              textFormat: Text.PlainText
              wrapMode: Text.WordWrap
              font.family: root.fontFam
              font.pixelSize: Style.font.bodySmall
              color: root.errorText !== "" ? root.urgentCol : root.fg
            }

            PanelActionButton {
              iconText: "󰅖"
              foreground: root.fgDim
              onClicked: Store.clearMessages()
            }
          }
        }

        PanelSeparator { Layout.fillWidth: true }

        // ==== MISSING CLI STATE ============================================
        Item {
          Layout.fillWidth: true
          Layout.fillHeight: true
          visible: root.cliMissing

          ColumnLayout {
            anchors.centerIn: parent
            width: Math.min(parent.width - Style.space(32), Style.space(420))
            spacing: Style.space(10)

            Text {
              Layout.alignment: Qt.AlignHCenter
              text: "\uf487"
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.icon * 2.2
              color: root.accentCol
            }
            Text {
              Layout.fillWidth: true
              horizontalAlignment: Text.AlignHCenter
              text: strings.t("panel.missingBinaryTitle")
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.title
              font.weight: Font.DemiBold
              color: root.fg
            }
            Text {
              Layout.fillWidth: true
              horizontalAlignment: Text.AlignHCenter
              wrapMode: Text.WordWrap
              text: strings.t("panel.missingBinaryHint")
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.bodySmall
              color: root.fgDim
            }
            Button {
              Layout.alignment: Qt.AlignHCenter
              text: root.cliBuilding ? strings.t("panel.buildingCli") : strings.t("panel.buildCli")
              bordered: true
              accent: root.accentCol
              enabled: !root.cliBuilding
              onClicked: {
                var svc = Store.service()
                if (svc) svc.buildAndInstallCli()
              }
            }
          }
        }

        LibraryView { id: libraryView; host: root; catalog: strings }
        AddView { id: addView; host: root; catalog: strings }
        SettingsView { host: root; catalog: strings }
        ReviewView { id: review; host: root; catalog: strings }

        // ==== COMPACT FOOTER ===============================================
        PanelSeparator {
          Layout.fillWidth: true
          visible: !root.cliMissing && root.items.length > 0
        }

        RowLayout {
          Layout.fillWidth: true
          visible: !root.cliMissing && root.items.length > 0
          spacing: Style.space(8)

          Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: {
              var base = strings.t("footer.summary")
                .arg(String(root.items.length))
                .arg(Store.formatBytes(root.appsTotalBytes))
              var rel = Store.formatRelativeTime(root.lastCheckedAt)
              if (rel !== "") {
                return base + " · " + strings.t("footer.checkedAgo").arg(rel)
              }
              return base
            }
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font.family: root.fontFam
            font.pixelSize: Style.font.caption
            color: root.fgDim
          }

          Text {
            visible: root.activeView === "library" && root.inspectorTab === "overview"
            text: strings.t("footer.hints")
            textFormat: Text.PlainText
            font.family: root.fontFam
            font.pixelSize: Style.font.caption
            color: root.fgFaint
          }
        }
      }
    }
  }

  Component.onCompleted: {
    if (manifest && manifest.version) Store.setExpectedVersion(String(manifest.version))
    syncFromStore(true)
    unsubscribe = Store.subscribe(function() { syncFromStore(false) })
  }

  Component.onDestruction: {
    if (unsubscribe) unsubscribe()
  }
}
