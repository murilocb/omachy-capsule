import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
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
  property string omarchyPath: Quickshell.env("OMARCHY_PATH") || ""

  readonly property string homeDir: Quickshell.env("HOME") || ""
  readonly property string capsuleBin: homeDir + "/.local/bin/capsule"

  // Reactive snapshots mirrored from Store.js
  property var items: []
  property var activeJobs: ({})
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
  property string expectedVersion: "0.4.0"
  property string noticeText: ""
  property string errorText: ""

  readonly property bool cliOutdated: !cliMissing && cliVersion !== "" && expectedVersion !== "" && cliVersion !== expectedVersion

  // Navigation & interaction state (never named state/visible/enabled/width/opacity)
  property bool pinned: false
  property bool pickingFile: false
  property string activeView: "library" // "library" | "add" | "settings"
  property string inspectorTab: "overview" // "overview" | "config"
  property string filterQuery: ""
  property string activeFilter: "all" // "all" | "favorites" | "running" | "updates" | "no_source"
  property int selectedIndex: 0
  property string selectedAppId: ""
  property string confirmRemoveId: ""
  property string confirmCleanId: ""

  // Add view state
  property string addSourceInput: ""
  property bool addInPlace: false
  property bool addAllowUnverified: false
  property var previewData: null
  property string previewStdout: ""
  property bool previewLoading: false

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
  property bool setSymlinks: true
  property bool setWatchFolder: true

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
  property string editArgs: ""
  property string editEnvText: ""
  property string editWrapper: ""
  property string editHidpi: "auto"
  property string editWayland: "auto"
  property bool editGamemode: false
  property bool editMangohud: false
  property bool editSandbox: false
  property bool editExtractAndRun: false
  property bool editAutostart: false

  property var unsubscribe: null
  property string fallbackListStdout: ""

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

  readonly property int noSourceCount: {
    var n = 0
    for (var i = 0; i < items.length; i++) if (!items[i].update_source && !items[i].hidden) n += 1
    return n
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
        if (f === "no_source" && it.update_source) continue
      }
      if (q) {
        var hay = ((it.name || "") + " " + (it.id || "") + " " + (it.categories || "")).toLowerCase()
        if (hay.indexOf(q) === -1) continue
      }
      out.push(it)
    }
    return out
  }

  readonly property var selectedApp: {
    if (filteredItems.length === 0) return null
    if (selectedIndex >= 0 && selectedIndex < filteredItems.length) return filteredItems[selectedIndex]
    return filteredItems[0]
  }

  readonly property var selectedJob: selectedApp ? (activeJobs[selectedApp.id] || null) : null
  readonly property string selectedReleaseUrl: selectedApp ? Store.releasePageUrl(selectedApp.update_source) : ""

  onSelectedAppChanged: {
    confirmRemoveId = ""
    confirmCleanId = ""
    if (selectedApp) {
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
    if (p.sandbox) parts.push("Sandbox")
    if (p.extract_and_run) parts.push("Extract&Run")
    if (p.autostart) parts.push("Autostart")
    if (p.wayland_hint && p.wayland_hint !== "auto") parts.push(p.wayland_hint)
    if (p.hidpi_scale && p.hidpi_scale !== "auto") parts.push("HiDPI:" + p.hidpi_scale)
    var envStr = Store.formatEnvMap(p.env)
    if (envStr !== "") parts.push("env")
    return parts.length > 0 ? parts.join(" · ") : strings.t("inspector.defaultProfile")
  }

  function ensureSelectedVisible() {
    var item = listRepeater.itemAt(selectedIndex)
    if (!item || !listFlick) return
    var top = item.y
    var bot = item.y + item.height
    if (top < listFlick.contentY) {
      listFlick.contentY = Math.max(0, top - Style.space(6))
    } else if (bot > listFlick.contentY + listFlick.height) {
      listFlick.contentY = Math.min(
        Math.max(0, listFlick.contentHeight - listFlick.height),
        bot - listFlick.height + Style.space(6)
      )
    }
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

  function syncFromStore() {
    items = Store.data.items || []
    activeJobs = Store.data.activeJobs || {}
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
    expectedVersion = Store.data.expectedVersion || "0.4.0"
    noticeText = Store.data.notice || ""
    errorText = Store.data.error || ""
    if (noticeText !== "") noticeClearTimer.restart()
    restoreSelectionById()
  }

  function loadSettingsForm() {
    var s = Store.data.settings || {}
    setDir = s.appimages_dir || (homeDir + "/AppImages")
    setAutoCheck = s.auto_check_enabled !== false
    setInterval = String(s.check_interval_minutes || 360)
    setNotify = s.notify_updates !== false
    setKeepBackup = s.keep_backup !== false
    setSymlinks = s.create_symlinks !== false
    setWatchFolder = s.watch_folder !== false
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

    var prof = item.launch_profile || {}
    editArgs = prof.args || ""
    editEnvText = Store.formatEnvMap(prof.env)
    editWrapper = prof.custom_wrapper || ""
    editHidpi = prof.hidpi_scale || "auto"
    editWayland = prof.wayland_hint || "auto"
    editGamemode = !!prof.gamemode
    editMangohud = !!prof.mangohud
    editSandbox = !!prof.sandbox
    editExtractAndRun = !!prof.extract_and_run
    editAutostart = !!prof.autostart
  }

  function saveEditor(item) {
    var svc = Store.service()
    if (!svc || !item) return
    var trimmedName = editDisplayName.trim()
    if (trimmedName !== editOrigCustomName) {
      svc.renameApp(item.id, trimmedName)
    }
    if (editRepo.trim() !== "" || editUrl.trim() !== "") {
      svc.saveSource(item.id, item.name, {
        kind: editKind,
        repo: editRepo.trim(),
        url: editUrl.trim(),
        glob: editGlob.trim(),
        tagPrefix: editTagPrefix.trim(),
        prereleases: editPrereleases,
        allowUnverified: editAllowUnverified
      })
    }
    svc.saveConfig(item.id, item.name, {
      args: editArgs.trim(),
      envText: editEnvText.trim(),
      wrapper: editWrapper.trim(),
      hidpi: editHidpi.trim() || "auto",
      wayland: editWayland.trim() || "auto",
      gamemode: editGamemode,
      mangohud: editMangohud,
      sandbox: editSandbox,
      extractAndRun: editExtractAndRun,
      autostart: editAutostart
    })
    inspectorTab = "overview"
  }

  function openView(viewName) {
    activeView = viewName
    if (viewName === "settings") {
      loadSettingsForm()
    } else if (viewName === "add") {
      Qt.callLater(function() { if (addInputField) addInputField.forceActiveFocus() })
    } else if (viewName === "library") {
      Qt.callLater(function() { if (searchField) searchField.forceActiveFocus() })
    }
  }

  function open(payloadJson) {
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
      svc.refreshStatus()
    } else if (!fallbackListProc.running) {
      fallbackListStdout = ""
      fallbackListProc.command = [capsuleBin, "--json", "list", "--all"]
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
    var kind = mode === "icon" ? "icon" : (mode === "import" ? "json" : "appimage")
    pickProc.command = [capsuleBin, "--json", "pick-file", "--kind", kind]
    pickProc.running = true
  }

  function runPreview(pathOrUrl) {
    var trimmed = String(pathOrUrl || "").trim()
    if (!trimmed) return
    if (previewProc.running) previewProc.running = false
    previewStdout = ""
    previewLoading = true
    previewProc.command = [capsuleBin, "--json", "preview", trimmed]
    previewProc.running = true
  }

  onOpenedChanged: {
    if (opened) {
      pickingFile = false
      syncFromStore()
      requestRefresh()
      confirmRemoveId = ""
      confirmCleanId = ""
      if (activeView === "library") {
        Qt.callLater(function() { if (searchField) searchField.forceActiveFocus() })
      } else if (activeView === "add") {
        Qt.callLater(function() { if (addInputField) addInputField.forceActiveFocus() })
      }
    } else {
      pickingFile = false
      confirmRemoveId = ""
      confirmCleanId = ""
    }
  }

  Process {
    id: pickProc
    stdout: SplitParser {
      onRead: function(line) { root.pickStdout += line + "\n" }
    }
    onExited: function(code) {
      root.pickingFile = false
      if (root.opened && root.activeView === "add") {
        Qt.callLater(function() { if (addInputField) addInputField.forceActiveFocus() })
      }
      if (code !== 0) return
      var env = Store.parseEnvelope(root.pickStdout)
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
        var svc2 = Store.service()
        if (svc2) svc2.importLibrary(chosen, false)
      }
    }
  }

  Process {
    id: previewProc
    stdout: SplitParser {
      onRead: function(line) { root.previewStdout += line + "\n" }
    }
    onExited: function(code) {
      root.previewLoading = false
      var env = Store.parseEnvelope(root.previewStdout)
      if (code === 0 && env.ok && env.data) {
        root.previewData = env.data
      } else {
        root.previewData = null
        Store.setError(env.error || "Failed to inspect source")
      }
    }
  }

  Process {
    id: fallbackListProc
    stdout: SplitParser {
      onRead: function(line) { root.fallbackListStdout += line + "\n" }
    }
    onExited: function(code) {
      if (code === 127) {
        Store.setCliMissing(true)
        return
      }
      var env = Store.parseEnvelope(root.fallbackListStdout)
      if (code === 0 && env.ok && Array.isArray(env.data)) {
        Store.setItems(env.data)
      }
    }
  }

  Timer {
    id: noticeClearTimer
    interval: 4500
    repeat: false
    onTriggered: Store.clearMessages()
  }

  Timer {
    id: confirmResetTimer
    interval: 4000
    repeat: false
    onTriggered: {
      root.confirmRemoveId = ""
      root.confirmCleanId = ""
    }
  }

  KeyboardPanel {
    id: panel
    anchorItem: root.anchorItem
    owner: root.barIdentity
    bar: root.bar
    open: root.opened && !root.pickingFile
    yielding: root.pinned
    centerOnBar: false
    padding: Style.spacing.panelPadding
    focusTarget: root.activeView === "add" ? addInputField : searchField
    contentWidth: panel.fittedContentWidth(Style.space(780))
    contentHeight: panel.fittedContentHeight(Style.space(550))

    Item {
      id: contentRoot
      anchors.fill: parent
      clip: true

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
        if (ev.modifiers & Qt.ControlModifier) {
          if (ev.key === Qt.Key_1) { root.openView("library"); ev.accepted = true; return }
          if (ev.key === Qt.Key_2) { root.openView("add"); ev.accepted = true; return }
          if (ev.key === Qt.Key_3) { root.openView("settings"); ev.accepted = true; return }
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
              horizontalPadding: Style.space(10)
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
              horizontalPadding: Style.space(10)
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
              horizontalPadding: Style.space(10)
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
            visible: !root.cliMissing && root.updateCount > 0
            iconText: "󰇚"
            iconSize: Style.font.bodySmall
            text: strings.t("panel.updateAll").arg(String(root.updateCount))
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
              if (svc) svc.syncFolder(false)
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
              text: strings.t("panel.outdatedBinaryHint").arg(root.cliVersion).arg(root.expectedVersion)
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

        // ===================================================================
        // VIEW 1: LIBRARY (2-PANE MASTER-DETAIL)
        // ===================================================================
        Item {
          Layout.fillWidth: true
          Layout.fillHeight: true
          visible: !root.cliMissing && root.activeView === "library"

          // Empty library state
          ColumnLayout {
            anchors.centerIn: parent
            width: Math.min(parent.width - Style.space(32), Style.space(420))
            visible: root.items.length === 0
            spacing: Style.space(10)

            Text {
              Layout.alignment: Qt.AlignHCenter
              text: "\uf487"
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.icon * 2.0
              color: root.fgDim
            }
            Text {
              Layout.fillWidth: true
              horizontalAlignment: Text.AlignHCenter
              text: strings.t("panel.emptyTitle")
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.title
              font.weight: Font.Medium
              color: root.fg
            }
            Text {
              Layout.fillWidth: true
              horizontalAlignment: Text.AlignHCenter
              wrapMode: Text.WordWrap
              text: strings.t("panel.emptyHint")
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.bodySmall
              color: root.fgDim
            }
            RowLayout {
              Layout.alignment: Qt.AlignHCenter
              spacing: Style.space(8)
              Button {
                iconText: "󰐕"
                text: strings.t("nav.add")
                bordered: true
                accent: root.accentCol
                onClicked: root.openView("add")
              }
              Button {
                iconText: "󰑐"
                text: strings.t("panel.sync")
                bordered: true
                onClicked: {
                  var svc = Store.service()
                  if (svc) svc.syncFolder(false)
                }
              }
            }
          }

          // Master-Detail split layout
          RowLayout {
            id: splitRow
            anchors.fill: parent
            visible: root.items.length > 0
            spacing: Style.space(12)

            // ---- LEFT PANE: Search + Filter Chips + App List --------------
            ColumnLayout {
              readonly property int paneW: Math.max(Style.space(240), Math.round(splitRow.width * 0.45))
              Layout.preferredWidth: paneW
              Layout.minimumWidth: paneW
              Layout.maximumWidth: paneW
              Layout.fillWidth: false
              Layout.fillHeight: true
              spacing: Style.space(8)

              TextField {
                id: searchField
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: strings.t("panel.searchPlaceholder")
                text: root.filterQuery
                foreground: root.fg
                accent: root.accentCol
                onTextChanged: {
                  root.filterQuery = text
                  root.selectedIndex = 0
                }
                Keys.onDownPressed: {
                  if (root.filteredItems.length > 0) {
                    root.selectedIndex = Math.min(root.filteredItems.length - 1, root.selectedIndex + 1)
                    root.ensureSelectedVisible()
                  }
                }
                Keys.onUpPressed: {
                  root.selectedIndex = Math.max(0, root.selectedIndex - 1)
                  root.ensureSelectedVisible()
                }
                Keys.onReturnPressed: function(ev) {
                  if (root.selectedApp) {
                    var svc = Store.service()
                    if (svc) svc.launchApp(root.selectedApp.id, (ev.modifiers & Qt.ShiftModifier) !== 0)
                    root.dismissIfUnpinned()
                  }
                }
              }

              Flow {
                Layout.fillWidth: true
                spacing: Style.space(4)

                Button {
                  text: strings.t("filter.all") + " (" + String(Math.max(0, root.items.length - root.hiddenCount)) + ")"
                  fontSize: Style.font.caption
                  horizontalPadding: Style.space(7)
                  verticalPadding: Style.space(3)
                  bordered: true
                  selected: root.activeFilter === "all"
                  foreground: root.activeFilter === "all" ? root.accentCol : root.fgDim
                  accent: root.accentCol
                  onClicked: { root.activeFilter = "all"; root.selectedIndex = 0 }
                }

                Button {
                  visible: root.favoritesCount > 0 || root.activeFilter === "favorites"
                  iconText: "󰓎"
                  iconSize: Style.font.caption
                  text: String(root.favoritesCount)
                  tooltipText: strings.t("filter.favorites")
                  fontSize: Style.font.caption
                  horizontalPadding: Style.space(7)
                  verticalPadding: Style.space(3)
                  bordered: true
                  selected: root.activeFilter === "favorites"
                  foreground: root.activeFilter === "favorites" ? root.accentCol : root.fgDim
                  accent: root.accentCol
                  onClicked: {
                    root.activeFilter = root.activeFilter === "favorites" ? "all" : "favorites"
                    root.selectedIndex = 0
                  }
                }

                Button {
                  visible: root.runningCount > 0 || root.activeFilter === "running"
                  iconText: "󰐊"
                  iconSize: Style.font.caption
                  text: strings.t("filter.running") + " (" + String(root.runningCount) + ")"
                  fontSize: Style.font.caption
                  horizontalPadding: Style.space(7)
                  verticalPadding: Style.space(3)
                  bordered: true
                  selected: root.activeFilter === "running"
                  foreground: root.activeFilter === "running" ? root.okCol : root.fgDim
                  accent: root.okCol
                  onClicked: {
                    root.activeFilter = root.activeFilter === "running" ? "all" : "running"
                    root.selectedIndex = 0
                  }
                }

                Button {
                  visible: root.updateCount > 0 || root.activeFilter === "updates"
                  iconText: "󰇚"
                  iconSize: Style.font.caption
                  text: strings.t("filter.updates") + " (" + String(root.updateCount) + ")"
                  fontSize: Style.font.caption
                  horizontalPadding: Style.space(7)
                  verticalPadding: Style.space(3)
                  bordered: true
                  selected: root.activeFilter === "updates"
                  foreground: root.warningCol
                  accent: root.warningCol
                  onClicked: {
                    root.activeFilter = root.activeFilter === "updates" ? "all" : "updates"
                    root.selectedIndex = 0
                  }
                }

                Button {
                  visible: root.noSourceCount > 0 || root.activeFilter === "no_source"
                  text: strings.t("filter.noSource") + " (" + String(root.noSourceCount) + ")"
                  fontSize: Style.font.caption
                  horizontalPadding: Style.space(7)
                  verticalPadding: Style.space(3)
                  bordered: true
                  selected: root.activeFilter === "no_source"
                  foreground: root.activeFilter === "no_source" ? root.accentCol : root.fgDim
                  accent: root.accentCol
                  onClicked: {
                    root.activeFilter = root.activeFilter === "no_source" ? "all" : "no_source"
                    root.selectedIndex = 0
                  }
                }

                Button {
                  visible: root.hiddenCount > 0 || root.activeFilter === "hidden"
                  iconText: "󰈉"
                  iconSize: Style.font.caption
                  text: strings.t("filter.hidden") + " (" + String(root.hiddenCount) + ")"
                  fontSize: Style.font.caption
                  horizontalPadding: Style.space(7)
                  verticalPadding: Style.space(3)
                  bordered: true
                  selected: root.activeFilter === "hidden"
                  foreground: root.activeFilter === "hidden" ? root.accentCol : root.fgDim
                  accent: root.accentCol
                  onClicked: {
                    root.activeFilter = root.activeFilter === "hidden" ? "all" : "hidden"
                    root.selectedIndex = 0
                  }
                }
              }

              // No filter matches
              Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: root.filteredItems.length === 0

                Text {
                  anchors.centerIn: parent
                  text: strings.t("panel.noMatches")
                  textFormat: Text.PlainText
                  font.family: root.fontFam
                  font.pixelSize: Style.font.bodySmall
                  color: root.fgDim
                }
              }

              // Scrollable App List with EdgeMist + slim scrollbar
              Item {
                id: listContainer
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: root.filteredItems.length > 0

                readonly property bool hasOverflow: listFlick.contentHeight > listFlick.height + 2

                Flickable {
                  id: listFlick
                  anchors.fill: parent
                  contentWidth: width
                  contentHeight: listColumn.implicitHeight
                  clip: true
                  boundsBehavior: Flickable.StopAtBounds

                  Column {
                    id: listColumn
                    width: listFlick.width - (listContainer.hasOverflow ? Style.space(8) : 0)
                    spacing: Style.space(4)

                    Repeater {
                      id: listRepeater
                      model: root.filteredItems

                      delegate: CursorSurface {
                        id: rowCard
                        required property var modelData
                        required property int index

                        readonly property bool isSelected: root.selectedIndex === index
                        readonly property var job: root.activeJobs[modelData.id] || null

                        width: listColumn.width
                        implicitHeight: rowLayout.implicitHeight + Style.space(12)
                        hasCursor: rowMouse.containsMouse
                        current: isSelected
                        bordered: true
                        foreground: root.fg
                        accent: root.accentCol

                        MouseArea {
                          id: rowMouse
                          anchors.fill: parent
                          hoverEnabled: true
                          acceptedButtons: Qt.LeftButton | Qt.RightButton
                          cursorShape: Qt.PointingHandCursor
                          onClicked: function(ev) {
                            root.selectedIndex = rowCard.index
                            if (ev.button === Qt.RightButton) {
                              root.inspectorTab = "overview"
                            }
                          }
                          onDoubleClicked: {
                            var svc = Store.service()
                            if (svc) svc.launchApp(modelData.id, false)
                            root.dismissIfUnpinned()
                          }
                        }

                        RowLayout {
                          id: rowLayout
                          anchors.left: parent.left
                          anchors.right: parent.right
                          anchors.verticalCenter: parent.verticalCenter
                          anchors.leftMargin: Style.space(8)
                          anchors.rightMargin: Style.space(6)
                          spacing: Style.space(9)

                          // Rounded icon backdrop
                          Rectangle {
                            Layout.preferredWidth: Style.space(34)
                            Layout.preferredHeight: Style.space(34)
                            radius: Style.cornerRadius
                            color: Util.alpha(root.fg, 0.08)
                            border.width: 1
                            border.color: Util.alpha(root.fg, 0.10)

                            Image {
                              id: rowIcon
                              anchors.fill: parent
                              anchors.margins: Style.space(3)
                              visible: !!modelData.icon_path && status === Image.Ready
                              source: modelData.icon_path ? ("file://" + modelData.icon_path) : ""
                              fillMode: Image.PreserveAspectFit
                              asynchronous: true
                              smooth: true
                              cache: false
                              sourceSize.width: 64
                              sourceSize.height: 64
                            }

                            Text {
                              anchors.centerIn: parent
                              visible: !rowIcon.visible
                              text: "\uf487"
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.icon * 1.05
                              color: root.fgDim
                            }

                            Rectangle {
                              visible: !!modelData.running
                              width: Style.space(8)
                              height: Style.space(8)
                              radius: width / 2
                              anchors.right: parent.right
                              anchors.bottom: parent.bottom
                              anchors.margins: -Style.space(1)
                              color: root.okCol
                              border.width: 1
                              border.color: Commons.Color.popups.background
                            }
                          }

                          ColumnLayout {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            spacing: Style.space(1)

                            RowLayout {
                              Layout.fillWidth: true
                              spacing: Style.space(5)

                              Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: modelData.name || modelData.id
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.family: root.fontFam
                                font.pixelSize: Style.font.body
                                font.weight: rowCard.isSelected ? Font.DemiBold : Font.Medium
                                color: modelData.file_exists === false ? root.urgentCol : root.fg
                              }

                              Text {
                                visible: !!modelData.update_available
                                text: "󰇚"
                                textFormat: Text.PlainText
                                font.family: root.fontFam
                                font.pixelSize: Style.font.bodySmall
                                color: root.warningCol
                              }
                            }

                            Text {
                              Layout.fillWidth: true
                              Layout.minimumWidth: 0
                              text: {
                                if (rowCard.job) {
                                  return strings.t("row.updating").arg(String(rowCard.job.percent || 0))
                                }
                                var parts = []
                                if (modelData.running) parts.push(strings.t("row.running"))
                                if (modelData.version) parts.push(modelData.version)
                                var sz = Store.formatBytes(modelData.size_bytes)
                                if (sz && sz !== "0 B") parts.push(sz)
                                if (modelData.file_exists === false) parts.push(strings.t("row.missingFile"))
                                return parts.join(" · ")
                              }
                              textFormat: Text.PlainText
                              elide: Text.ElideRight
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              color: rowCard.job ? root.accentCol : (modelData.running ? root.okCol : root.fgDim)
                            }
                          }

                          PanelActionButton {
                            iconText: modelData.favorite ? "󰓎" : "󰓒"
                            tooltipText: strings.t("row.favorite")
                            foreground: modelData.favorite ? root.accentCol : root.fgFaint
                            hoverColor: root.accentCol
                            onClicked: {
                              var svc = Store.service()
                              if (svc) svc.toggleFavorite(modelData.id, modelData.name, !modelData.favorite)
                            }
                          }
                        }
                      }
                    }
                  }
                }

                EdgeMist {
                  anchors.top: parent.top
                  anchors.left: parent.left
                  anchors.right: parent.right
                  height: Style.space(18)
                  edge: "top"
                  tint: Commons.Color.popups.background
                  visible: listContainer.hasOverflow && listFlick.contentY > 2
                }

                EdgeMist {
                  anchors.bottom: parent.bottom
                  anchors.left: parent.left
                  anchors.right: parent.right
                  height: Style.space(22)
                  edge: "bottom"
                  tint: Commons.Color.popups.background
                  visible: listContainer.hasOverflow && (listFlick.contentY + listFlick.height) < (listFlick.contentHeight - 2)
                }

                Rectangle {
                  visible: listContainer.hasOverflow
                  anchors.top: parent.top
                  anchors.bottom: parent.bottom
                  anchors.right: parent.right
                  anchors.topMargin: Style.space(2)
                  anchors.bottomMargin: Style.space(2)
                  width: Style.space(3)
                  radius: width / 2
                  color: Util.alpha(root.fg, 0.08)

                  Rectangle {
                    width: parent.width
                    radius: width / 2
                    color: Util.alpha(root.accentCol, 0.55)
                    y: listFlick.contentHeight > 0
                      ? Math.max(0, Math.min(parent.height - height, (listFlick.contentY / listFlick.contentHeight) * parent.height))
                      : 0
                    height: listFlick.contentHeight > 0
                      ? Math.max(Style.space(24), (listFlick.height / listFlick.contentHeight) * parent.height)
                      : parent.height
                  }
                }
              }
            }

            // Vertical hairline separator
            Rectangle {
              Layout.fillHeight: true
              Layout.preferredWidth: 1
              Layout.minimumWidth: 1
              Layout.maximumWidth: 1
              color: root.borderHairline
            }

            // ---- RIGHT PANE: SELECTED APP INSPECTOR -----------------------
            Item {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              Layout.fillHeight: true
              clip: true

              Text {
                anchors.centerIn: parent
                width: parent.width - Style.space(24)
                visible: root.selectedApp === null
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: strings.t("inspector.selectPrompt")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.bodySmall
                color: root.fgDim
              }

              ColumnLayout {
                anchors.fill: parent
                visible: root.selectedApp !== null
                spacing: Style.space(10)

                // Hero App Header
                RowLayout {
                  Layout.fillWidth: true
                  spacing: Style.space(12)

                  Rectangle {
                    Layout.preferredWidth: Style.space(52)
                    Layout.preferredHeight: Style.space(52)
                    radius: Style.cornerRadius
                    color: Util.alpha(root.fg, 0.08)
                    border.width: 1
                    border.color: root.borderHairline

                    Image {
                      id: heroIcon
                      anchors.fill: parent
                      anchors.margins: Style.space(5)
                      visible: root.selectedApp && !!root.selectedApp.icon_path && status === Image.Ready
                      source: (root.selectedApp && root.selectedApp.icon_path) ? ("file://" + root.selectedApp.icon_path) : ""
                      fillMode: Image.PreserveAspectFit
                      asynchronous: true
                      smooth: true
                      cache: false
                      sourceSize.width: 128
                      sourceSize.height: 128
                    }

                    Text {
                      anchors.centerIn: parent
                      visible: !heroIcon.visible
                      text: "\uf487"
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.icon * 1.5
                      color: root.fgDim
                    }

                    Rectangle {
                      visible: root.selectedApp && !!root.selectedApp.running
                      width: Style.space(10)
                      height: Style.space(10)
                      radius: width / 2
                      anchors.right: parent.right
                      anchors.bottom: parent.bottom
                      anchors.margins: -Style.space(2)
                      color: root.okCol
                      border.width: 2
                      border.color: Commons.Color.popups.background
                    }
                  }

                  ColumnLayout {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: Style.space(2)

                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      text: root.selectedApp ? (root.selectedApp.name || root.selectedApp.id) : ""
                      textFormat: Text.PlainText
                      elide: Text.ElideRight
                      font.family: root.fontFam
                      font.pixelSize: Style.font.title
                      font.weight: Font.DemiBold
                      color: root.fg
                    }

                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      text: {
                        if (!root.selectedApp) return ""
                        var parts = []
                        if (root.selectedApp.version) parts.push("v" + root.selectedApp.version)
                        if (root.selectedApp.format) parts.push(root.selectedApp.format.replace("type2-", ""))
                        var sz = Store.formatBytes(root.selectedApp.size_bytes)
                        if (sz && sz !== "0 B") parts.push(sz)
                        return parts.join(" · ")
                      }
                      textFormat: Text.PlainText
                      elide: Text.ElideRight
                      font.family: root.fontFam
                      font.pixelSize: Style.font.caption
                      color: root.fgDim
                    }

                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      visible: root.selectedApp && !!root.selectedApp.hidden
                      text: "󰈉 " + strings.t("row.hidden")
                      textFormat: Text.PlainText
                      elide: Text.ElideRight
                      font.family: root.fontFam
                      font.pixelSize: Style.font.caption
                      color: root.fgDim
                    }

                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      visible: root.selectedApp && !!root.selectedApp.update_available
                      text: root.selectedApp && root.selectedApp.update_source
                        ? ("󰇚 " + (root.selectedApp.version || "?") + " → " + (root.selectedApp.update_source.available_version || "latest"))
                        : ""
                      textFormat: Text.PlainText
                      elide: Text.ElideRight
                      font.family: root.fontFam
                      font.pixelSize: Style.font.caption
                      font.weight: Font.DemiBold
                      color: root.warningCol
                    }
                  }
                }

                // Live Update Progress Bar
                ColumnLayout {
                  Layout.fillWidth: true
                  visible: root.selectedJob !== null
                  spacing: Style.space(4)

                  RowLayout {
                    Layout.fillWidth: true
                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      text: root.selectedJob
                        ? (root.selectedJob.message || strings.t("row.updating").arg(String(root.selectedJob.percent || 0)))
                        : ""
                      textFormat: Text.PlainText
                      elide: Text.ElideRight
                      font.family: root.fontFam
                      font.pixelSize: Style.font.caption
                      color: root.accentCol
                    }
                    Text {
                      visible: root.selectedJob && !!root.selectedJob.usedDelta
                      text: strings.t("row.delta")
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.caption
                      color: root.okCol
                    }
                    Text {
                      text: root.selectedJob ? (String(root.selectedJob.percent || 0) + "%") : ""
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.caption
                      color: root.fgDim
                    }
                  }

                  Rectangle {
                    Layout.fillWidth: true
                    height: Style.space(5)
                    radius: height / 2
                    color: Util.alpha(root.fg, 0.12)

                    Rectangle {
                      height: parent.height
                      radius: parent.radius
                      color: root.accentCol
                      width: parent.width * Math.max(0.03, Math.min(1.0, (root.selectedJob ? (root.selectedJob.percent || 0) : 0) / 100.0))
                      Behavior on width {
                        NumberAnimation {
                          duration: Style.duration(140)
                          easing.type: Easing.OutCubic
                        }
                      }
                    }
                  }
                }

                // Primary Action Buttons + Inspector Sub-tabs
                RowLayout {
                  Layout.fillWidth: true
                  spacing: Style.space(6)

                  Button {
                    iconText: "󰐊"
                    iconSize: Style.font.bodySmall
                    text: (root.selectedApp && root.selectedApp.running) ? strings.t("row.focus") : strings.t("row.launch")
                    fontSize: Style.font.bodySmall
                    horizontalPadding: Style.space(12)
                    verticalPadding: Style.space(5)
                    bordered: true
                    selected: true
                    foreground: root.accentCol
                    accent: root.accentCol
                    onClicked: {
                      var svc = Store.service()
                      if (svc && root.selectedApp) svc.launchApp(root.selectedApp.id, false)
                      root.dismissIfUnpinned()
                    }
                  }

                  Button {
                    visible: root.selectedApp && !!root.selectedApp.update_available && !root.selectedJob
                    iconText: "󰇚"
                    iconSize: Style.font.bodySmall
                    text: strings.t("row.update")
                    fontSize: Style.font.bodySmall
                    horizontalPadding: Style.space(10)
                    verticalPadding: Style.space(5)
                    bordered: true
                    foreground: root.warningCol
                    accent: root.warningCol
                    onClicked: {
                      var svc = Store.service()
                      if (svc && root.selectedApp) {
                        var allowUnv = root.selectedApp.update_source ? !!root.selectedApp.update_source.allow_unverified : false
                        svc.queueUpdate(root.selectedApp.id, allowUnv)
                      }
                    }
                  }

                  Button {
                    visible: root.selectedApp && !!root.selectedApp.running
                    iconText: "󰓛"
                    iconSize: Style.font.bodySmall
                    text: strings.t("row.quit")
                    fontSize: Style.font.bodySmall
                    horizontalPadding: Style.space(10)
                    verticalPadding: Style.space(5)
                    bordered: true
                    foreground: root.urgentCol
                    accent: root.urgentCol
                    onClicked: {
                      var svc = Store.service()
                      if (svc && root.selectedApp) svc.quitApp(root.selectedApp.id, root.selectedApp.name)
                    }
                  }

                  Item { Layout.fillWidth: true }

                  Button {
                    text: strings.t("inspector.overview")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(8)
                    verticalPadding: Style.space(4)
                    bordered: true
                    selected: root.inspectorTab === "overview"
                    foreground: root.inspectorTab === "overview" ? root.accentCol : root.fgDim
                    accent: root.accentCol
                    onClicked: root.inspectorTab = "overview"
                  }

                  Button {
                    iconText: "󰒓"
                    iconSize: Style.font.caption
                    text: strings.t("inspector.config")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(8)
                    verticalPadding: Style.space(4)
                    bordered: true
                    selected: root.inspectorTab === "config"
                    foreground: root.inspectorTab === "config" ? root.accentCol : root.fgDim
                    accent: root.accentCol
                    onClicked: {
                      if (root.selectedApp) root.loadConfigFormFor(root.selectedApp)
                      root.inspectorTab = "config"
                    }
                  }
                }

                PanelSeparator { Layout.fillWidth: true }

                // Scrollable Inspector Content Area (Overview or Configure)
                Item {
                  id: inspectorScrollContainer
                  Layout.fillWidth: true
                  Layout.fillHeight: true

                  readonly property bool hasOverflow: inspectorFlick.contentHeight > inspectorFlick.height + 2

                  Flickable {
                    id: inspectorFlick
                    anchors.fill: parent
                    contentWidth: width
                    contentHeight: inspectorStack.implicitHeight
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds

                    Item {
                      id: inspectorStack
                      width: inspectorFlick.width - (inspectorScrollContainer.hasOverflow ? Style.space(8) : 0)
                      implicitHeight: root.inspectorTab === "overview" ? overviewCol.implicitHeight : configCol.implicitHeight

                      // ---- SUB-TAB A: OVERVIEW ----------------------------
                      ColumnLayout {
                        id: overviewCol
                        width: parent.width
                        visible: root.inspectorTab === "overview"
                        spacing: Style.space(10)

                        PanelSectionHeader {
                          text: strings.t("inspector.actions")
                          foreground: root.fg
                        }

                        GridLayout {
                          Layout.fillWidth: true
                          columns: 2
                          columnSpacing: Style.space(6)
                          rowSpacing: Style.space(6)

                          Button {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: "󰐊"
                            iconSize: Style.font.caption
                            text: strings.t("menu.newInstance")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) svc.launchApp(root.selectedApp.id, true)
                              root.dismissIfUnpinned()
                            }
                          }

                          // Desktop Actions parsed from [Desktop Action ...]
                          Repeater {
                            model: (root.selectedApp && root.selectedApp.actions) ? root.selectedApp.actions : []
                            delegate: Button {
                              required property var modelData
                              Layout.fillWidth: true
                              Layout.preferredWidth: 1
                              leftAlign: true
                              iconText: "󰐊"
                              iconSize: Style.font.caption
                              text: modelData.name || modelData.id
                              fontSize: Style.font.caption
                              horizontalPadding: Style.space(9)
                              verticalPadding: Style.space(5)
                              bordered: true
                              accent: root.accentCol
                              onClicked: {
                                var svc = Store.service()
                                if (svc && root.selectedApp) svc.launchAction(root.selectedApp.id, modelData.id)
                                root.dismissIfUnpinned()
                              }
                            }
                          }

                          Button {
                            visible: root.selectedApp && !!root.selectedApp.update_source
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: "󰔪"
                            iconSize: Style.font.caption
                            text: strings.t("menu.checkUpdate")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) svc.checkUpdates(root.selectedApp.id, false)
                            }
                          }

                          Button {
                            visible: root.selectedReleaseUrl !== ""
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: "󰌹"
                            iconSize: Style.font.caption
                            text: strings.t("menu.openRelease")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc) svc.openUrl(root.selectedReleaseUrl)
                              root.dismissIfUnpinned()
                            }
                          }

                          Button {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: "󰉋"
                            iconSize: Style.font.caption
                            text: strings.t("menu.openFolder")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) svc.openFolder(root.selectedApp.file_path)
                              root.dismissIfUnpinned()
                            }
                          }

                          Button {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: "󰝰"
                            iconSize: Style.font.caption
                            text: strings.t("menu.extract")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) svc.extractApp(root.selectedApp.id, root.selectedApp.name)
                              root.dismissIfUnpinned()
                            }
                          }

                          Button {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: "󰆏"
                            iconSize: Style.font.caption
                            text: strings.t("menu.copyCli")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) svc.copyToClipboard("capsule launch " + root.selectedApp.id, "CLI command")
                            }
                          }

                          Button {
                            visible: root.selectedApp && !!root.selectedApp.sha256
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: "󰆏"
                            iconSize: Style.font.caption
                            text: strings.t("menu.copySha")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) svc.copyToClipboard(root.selectedApp.sha256, "SHA-256")
                            }
                          }

                          Button {
                            visible: root.selectedApp && !!root.selectedApp.can_rollback && !root.selectedJob
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: "󰕌"
                            iconSize: Style.font.caption
                            text: strings.t("menu.rollback")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) svc.rollbackApp(root.selectedApp.id, root.selectedApp.name)
                            }
                          }

                          Button {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: (root.selectedApp && root.selectedApp.hidden) ? "󰈈" : "󰈉"
                            iconSize: Style.font.caption
                            text: (root.selectedApp && root.selectedApp.hidden) ? strings.t("menu.unhide") : strings.t("menu.hide")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) {
                                svc.setHidden(root.selectedApp.id, root.selectedApp.name, !root.selectedApp.hidden)
                              }
                            }
                          }
                        }

                        PanelSectionHeader {
                          text: strings.t("inspector.details")
                          foreground: root.fg
                        }

                        Rectangle {
                          Layout.fillWidth: true
                          implicitHeight: detailsCol.implicitHeight + Style.space(16)
                          radius: Style.cornerRadius
                          color: root.subtleFill
                          border.width: 1
                          border.color: root.borderHairline

                          ColumnLayout {
                            id: detailsCol
                            anchors.fill: parent
                            anchors.margins: Style.space(8)
                            spacing: Style.space(6)

                            RowLayout {
                              Layout.fillWidth: true
                              spacing: Style.space(8)
                              Text {
                                text: strings.t("inspector.sourceLabel")
                                textFormat: Text.PlainText
                                font.family: root.fontFam
                                font.pixelSize: Style.font.caption
                                color: root.fgDim
                              }
                              Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                horizontalAlignment: Text.AlignRight
                                elide: Text.ElideRight
                                text: {
                                  if (!root.selectedApp || !root.selectedApp.update_source) return strings.t("inspector.noSource")
                                  var s = root.selectedApp.update_source
                                  return (s.kind || "") + ":" + (s.repo || s.url || "")
                                }
                                textFormat: Text.PlainText
                                font.family: root.fontFam
                                font.pixelSize: Style.font.caption
                                color: (root.selectedApp && root.selectedApp.update_source) ? root.accentCol : root.fgFaint
                              }
                            }

                            RowLayout {
                              Layout.fillWidth: true
                              spacing: Style.space(8)
                              Text {
                                text: strings.t("inspector.launchLabel")
                                textFormat: Text.PlainText
                                font.family: root.fontFam
                                font.pixelSize: Style.font.caption
                                color: root.fgDim
                              }
                              Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                horizontalAlignment: Text.AlignRight
                                elide: Text.ElideRight
                                text: root.launchProfileSummary(root.selectedApp)
                                textFormat: Text.PlainText
                                font.family: root.fontFam
                                font.pixelSize: Style.font.caption
                                color: root.fg
                              }
                            }

                            RowLayout {
                              Layout.fillWidth: true
                              spacing: Style.space(8)
                              Text {
                                text: strings.t("inspector.fileLabel")
                                textFormat: Text.PlainText
                                font.family: root.fontFam
                                font.pixelSize: Style.font.caption
                                color: root.fgDim
                              }
                              Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                horizontalAlignment: Text.AlignRight
                                elide: Text.ElideMiddle
                                text: root.selectedApp ? root.shortPath(root.selectedApp.file_path) : ""
                                textFormat: Text.PlainText
                                font.family: root.fontFam
                                font.pixelSize: Style.font.caption
                                color: root.fgDim
                              }
                            }
                          }
                        }

                        PanelSectionHeader {
                          text: strings.t("inspector.danger")
                          foreground: root.fg
                        }

                        GridLayout {
                          Layout.fillWidth: true
                          columns: 2
                          columnSpacing: Style.space(6)
                          rowSpacing: Style.space(6)

                          Button {
                            readonly property bool armed: root.selectedApp && root.confirmRemoveId === root.selectedApp.id
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: armed ? "󰄬" : "󰆴"
                            iconSize: Style.font.caption
                            text: armed ? strings.t("menu.confirmRemove") : strings.t("menu.remove")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            foreground: root.urgentCol
                            accent: root.urgentCol
                            bordered: true
                            selected: armed
                            onClicked: {
                              if (!root.selectedApp) return
                              if (!armed) {
                                root.confirmCleanId = ""
                                root.confirmRemoveId = root.selectedApp.id
                                confirmResetTimer.restart()
                              } else {
                                root.confirmRemoveId = ""
                                var svc = Store.service()
                                if (svc) svc.removeApp(root.selectedApp.id, root.selectedApp.name, true, false)
                              }
                            }
                          }

                          Button {
                            readonly property bool armed: root.selectedApp && root.confirmCleanId === root.selectedApp.id
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftAlign: true
                            iconText: armed ? "󰄬" : "󰆴"
                            iconSize: Style.font.caption
                            text: armed ? strings.t("menu.confirmClean") : strings.t("menu.removeClean")
                            fontSize: Style.font.caption
                            horizontalPadding: Style.space(9)
                            verticalPadding: Style.space(5)
                            foreground: root.urgentCol
                            accent: root.urgentCol
                            bordered: true
                            selected: armed
                            onClicked: {
                              if (!root.selectedApp) return
                              if (!armed) {
                                root.confirmRemoveId = ""
                                root.confirmCleanId = root.selectedApp.id
                                confirmResetTimer.restart()
                              } else {
                                root.confirmCleanId = ""
                                var svc = Store.service()
                                if (svc) svc.removeApp(root.selectedApp.id, root.selectedApp.name, true, true)
                              }
                            }
                          }
                        }
                      }

                      // ---- SUB-TAB B: PER-APP CONFIGURE -------------------
                      ColumnLayout {
                        id: configCol
                        width: parent.width
                        visible: root.inspectorTab === "config"
                        spacing: Style.space(8)

                        PanelSectionHeader {
                          text: strings.t("editor.nameSection")
                          foreground: root.fg
                        }

                        TextField {
                          Layout.fillWidth: true
                          Layout.minimumWidth: 0
                          placeholderText: strings.t("editor.displayName")
                          text: root.editDisplayName
                          foreground: root.fg
                          accent: root.accentCol
                          onTextChanged: root.editDisplayName = text
                        }

                        PanelSectionHeader {
                          text: strings.t("editor.sourceSection")
                          foreground: root.fg
                        }

                        Flow {
                          Layout.fillWidth: true
                          spacing: Style.space(4)
                          Repeater {
                            model: ["github", "gitlab", "codeberg", "zsync", "static"]
                            delegate: Button {
                              required property string modelData
                              text: modelData
                              fontSize: Style.font.caption
                              horizontalPadding: Style.space(8)
                              verticalPadding: Style.space(4)
                              selected: root.editKind === modelData
                              bordered: true
                              accent: root.accentCol
                              onClicked: root.editKind = modelData
                            }
                          }
                        }

                        TextField {
                          Layout.fillWidth: true
                          Layout.minimumWidth: 0
                          visible: root.editKind === "github" || root.editKind === "gitlab" || root.editKind === "codeberg" || root.editKind === "forgejo"
                          placeholderText: strings.t("editor.repo")
                          text: root.editRepo
                          foreground: root.fg
                          accent: root.accentCol
                          onTextChanged: root.editRepo = text
                        }

                        TextField {
                          Layout.fillWidth: true
                          Layout.minimumWidth: 0
                          visible: root.editKind === "zsync" || root.editKind === "static" || root.editKind === "gitlab" || root.editKind === "forgejo"
                          placeholderText: strings.t("editor.url")
                          text: root.editUrl
                          foreground: root.fg
                          accent: root.accentCol
                          onTextChanged: root.editUrl = text
                        }

                        RowLayout {
                          Layout.fillWidth: true
                          spacing: Style.space(6)
                          TextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: strings.t("editor.glob")
                            text: root.editGlob
                            foreground: root.fg
                            accent: root.accentCol
                            onTextChanged: root.editGlob = text
                          }
                          TextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: strings.t("editor.tagPrefix")
                            text: root.editTagPrefix
                            foreground: root.fg
                            accent: root.accentCol
                            onTextChanged: root.editTagPrefix = text
                          }
                        }

                        GridLayout {
                          Layout.fillWidth: true
                          columns: 2
                          columnSpacing: Style.space(10)
                          rowSpacing: Style.space(4)

                          RowLayout {
                            Layout.fillWidth: true
                            Text {
                              Layout.fillWidth: true
                              Layout.minimumWidth: 0
                              elide: Text.ElideRight
                              text: strings.t("editor.prereleases")
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              color: root.fgDim
                            }
                            ToggleSwitch {
                              checked: root.editPrereleases
                              onToggled: root.editPrereleases = !root.editPrereleases
                            }
                          }

                          RowLayout {
                            Layout.fillWidth: true
                            Text {
                              Layout.fillWidth: true
                              Layout.minimumWidth: 0
                              elide: Text.ElideRight
                              text: strings.t("editor.allowUnverified")
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              color: root.fgDim
                            }
                            ToggleSwitch {
                              checked: root.editAllowUnverified
                              onToggled: root.editAllowUnverified = !root.editAllowUnverified
                            }
                          }
                        }

                        PanelSectionHeader {
                          text: strings.t("editor.launchSection")
                          foreground: root.fg
                        }

                        TextField {
                          Layout.fillWidth: true
                          Layout.minimumWidth: 0
                          placeholderText: strings.t("editor.args")
                          text: root.editArgs
                          foreground: root.fg
                          accent: root.accentCol
                          onTextChanged: root.editArgs = text
                        }

                        TextField {
                          Layout.fillWidth: true
                          Layout.minimumWidth: 0
                          placeholderText: strings.t("editor.env")
                          text: root.editEnvText
                          foreground: root.fg
                          accent: root.accentCol
                          onTextChanged: root.editEnvText = text
                        }

                        TextField {
                          Layout.fillWidth: true
                          Layout.minimumWidth: 0
                          placeholderText: strings.t("editor.wrapper")
                          text: root.editWrapper
                          foreground: root.fg
                          accent: root.accentCol
                          onTextChanged: root.editWrapper = text
                        }

                        RowLayout {
                          Layout.fillWidth: true
                          spacing: Style.space(6)
                          TextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: strings.t("editor.hidpi")
                            text: root.editHidpi
                            foreground: root.fg
                            accent: root.accentCol
                            onTextChanged: root.editHidpi = text
                          }
                          TextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: strings.t("editor.wayland")
                            text: root.editWayland
                            foreground: root.fg
                            accent: root.accentCol
                            onTextChanged: root.editWayland = text
                          }
                        }

                        GridLayout {
                          Layout.fillWidth: true
                          columns: 2
                          columnSpacing: Style.space(10)
                          rowSpacing: Style.space(4)

                          RowLayout {
                            Layout.fillWidth: true
                            Text {
                              Layout.fillWidth: true
                              Layout.minimumWidth: 0
                              elide: Text.ElideRight
                              text: strings.t("editor.gamemode")
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              color: root.fgDim
                            }
                            ToggleSwitch {
                              checked: root.editGamemode
                              onToggled: root.editGamemode = !root.editGamemode
                            }
                          }

                          RowLayout {
                            Layout.fillWidth: true
                            Text {
                              Layout.fillWidth: true
                              Layout.minimumWidth: 0
                              elide: Text.ElideRight
                              text: strings.t("editor.mangohud")
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              color: root.fgDim
                            }
                            ToggleSwitch {
                              checked: root.editMangohud
                              onToggled: root.editMangohud = !root.editMangohud
                            }
                          }

                          RowLayout {
                            Layout.fillWidth: true
                            Text {
                              Layout.fillWidth: true
                              Layout.minimumWidth: 0
                              elide: Text.ElideRight
                              text: strings.t("editor.sandbox")
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              color: root.fgDim
                            }
                            ToggleSwitch {
                              checked: root.editSandbox
                              onToggled: root.editSandbox = !root.editSandbox
                            }
                          }

                          RowLayout {
                            Layout.fillWidth: true
                            Text {
                              Layout.fillWidth: true
                              Layout.minimumWidth: 0
                              elide: Text.ElideRight
                              text: strings.t("editor.extractAndRun")
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              color: root.fgDim
                            }
                            ToggleSwitch {
                              checked: root.editExtractAndRun
                              onToggled: root.editExtractAndRun = !root.editExtractAndRun
                            }
                          }

                          RowLayout {
                            Layout.fillWidth: true
                            Text {
                              Layout.fillWidth: true
                              Layout.minimumWidth: 0
                              elide: Text.ElideRight
                              text: strings.t("editor.autostart")
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              color: root.fgDim
                            }
                            ToggleSwitch {
                              checked: root.editAutostart
                              onToggled: root.editAutostart = !root.editAutostart
                            }
                          }
                        }

                        Flow {
                          Layout.fillWidth: true
                          Layout.topMargin: Style.space(4)
                          spacing: Style.space(6)

                          Button {
                            iconText: "󰋩"
                            iconSize: Style.font.caption
                            text: strings.t("editor.chooseIcon")
                            fontSize: Style.font.caption
                            bordered: true
                            onClicked: {
                              if (root.selectedApp) root.startFilePick("icon", root.selectedApp.id, root.selectedApp.name)
                            }
                          }

                          Button {
                            iconText: "󰑐"
                            iconSize: Style.font.caption
                            text: strings.t("editor.resetIcon")
                            fontSize: Style.font.caption
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) svc.resetIcon(root.selectedApp.id, root.selectedApp.name)
                            }
                          }

                          Button {
                            visible: root.selectedApp && !!root.selectedApp.update_source
                            text: strings.t("editor.clearSource")
                            fontSize: Style.font.caption
                            foreground: root.urgentCol
                            bordered: true
                            onClicked: {
                              var svc = Store.service()
                              if (svc && root.selectedApp) svc.saveSource(root.selectedApp.id, root.selectedApp.name, { clear: true })
                              root.inspectorTab = "overview"
                            }
                          }

                          Button {
                            iconText: "󰄬"
                            iconSize: Style.font.caption
                            text: strings.t("editor.save")
                            fontSize: Style.font.caption
                            bordered: true
                            selected: true
                            accent: root.accentCol
                            foreground: root.accentCol
                            onClicked: root.saveEditor(root.selectedApp)
                          }
                        }
                      }
                    }
                  }

                  EdgeMist {
                    anchors.bottom: parent.bottom
                    anchors.left: parent.left
                    anchors.right: parent.right
                    height: Style.space(20)
                    edge: "bottom"
                    tint: Commons.Color.popups.background
                    visible: inspectorScrollContainer.hasOverflow && (inspectorFlick.contentY + inspectorFlick.height) < (inspectorFlick.contentHeight - 2)
                  }

                  Rectangle {
                    visible: inspectorScrollContainer.hasOverflow
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.right: parent.right
                    width: Style.space(3)
                    radius: width / 2
                    color: Util.alpha(root.fg, 0.08)

                    Rectangle {
                      width: parent.width
                      radius: width / 2
                      color: Util.alpha(root.accentCol, 0.55)
                      y: inspectorFlick.contentHeight > 0
                        ? Math.max(0, Math.min(parent.height - height, (inspectorFlick.contentY / inspectorFlick.contentHeight) * parent.height))
                        : 0
                      height: inspectorFlick.contentHeight > 0
                        ? Math.max(Style.space(24), (inspectorFlick.height / inspectorFlick.contentHeight) * parent.height)
                        : parent.height
                    }
                  }
                }
              }
            }
          }
        }

        // ===================================================================
        // VIEW 2: ADD APPIMAGE OR REPOSITORY (DEDICATED SPACIOUS PAGE)
        // ===================================================================
        Flickable {
          Layout.fillWidth: true
          Layout.fillHeight: true
          visible: !root.cliMissing && root.activeView === "add"
          contentWidth: width
          contentHeight: addPageCol.implicitHeight
          clip: true
          boundsBehavior: Flickable.StopAtBounds

          ColumnLayout {
            id: addPageCol
            width: parent.width
            spacing: Style.space(12)

            ColumnLayout {
              Layout.fillWidth: true
              spacing: Style.space(4)

              Text {
                Layout.fillWidth: true
                text: strings.t("integrate.title")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.title
                font.weight: Font.DemiBold
                color: root.fg
              }

              Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                wrapMode: Text.WordWrap
                text: strings.t("integrate.subtitle")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.bodySmall
                color: root.fgDim
              }
            }

            RowLayout {
              Layout.fillWidth: true
              spacing: Style.space(8)

              TextField {
                id: addInputField
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: strings.t("integrate.placeholder")
                text: root.addSourceInput
                foreground: root.fg
                accent: root.accentCol
                onTextChanged: root.addSourceInput = text
                onAccepted: root.runPreview(text)
              }

              Button {
                iconText: "󰉋"
                iconSize: Style.font.bodySmall
                text: strings.t("integrate.browse")
                fontSize: Style.font.bodySmall
                bordered: true
                onClicked: root.startFilePick("add", "", "")
              }

              Button {
                iconText: "󰍉"
                iconSize: Style.font.bodySmall
                text: strings.t("integrate.preview")
                fontSize: Style.font.bodySmall
                bordered: true
                enabled: root.addSourceInput.trim().length > 0 && !root.previewLoading
                onClicked: root.runPreview(root.addSourceInput)
              }
            }

            // Preview card (when inspected)
            Rectangle {
              Layout.fillWidth: true
              visible: root.previewData !== null
              implicitHeight: previewCardCol.implicitHeight + Style.space(18)
              radius: Style.cornerRadius
              color: Util.alpha(root.accentCol, 0.10)
              border.width: 1
              border.color: Util.alpha(root.accentCol, 0.40)

              ColumnLayout {
                id: previewCardCol
                anchors.fill: parent
                anchors.margins: Style.space(9)
                spacing: Style.space(4)

                Text {
                  Layout.fillWidth: true
                  Layout.minimumWidth: 0
                  elide: Text.ElideRight
                  text: {
                    if (!root.previewData) return ""
                    if (root.previewData.is_repo) {
                      return strings.t("integrate.repoSummary")
                        .arg(root.previewData.version || "latest")
                        .arg(root.previewData.asset_name || "")
                        .arg(root.previewData.verification || "none")
                    }
                    return (root.previewData.name || "") + "  ·  " + strings.t("integrate.format")
                      .arg(root.previewData.format || "unknown")
                      .arg(root.previewData.arch || "x86_64")
                  }
                  textFormat: Text.PlainText
                  font.family: root.fontFam
                  font.pixelSize: Style.font.body
                  font.weight: Font.DemiBold
                  color: root.accentCol
                }

                Text {
                  Layout.fillWidth: true
                  Layout.minimumWidth: 0
                  visible: root.previewData && !!root.previewData.suggested_source
                  elide: Text.ElideRight
                  text: root.previewData && root.previewData.suggested_source
                    ? strings.t("integrate.suggestedSource")
                        .arg(root.previewData.suggested_source.kind || "")
                        .arg(root.previewData.suggested_source.repo || root.previewData.suggested_source.url || "")
                    : ""
                  textFormat: Text.PlainText
                  font.family: root.fontFam
                  font.pixelSize: Style.font.bodySmall
                  color: root.okCol
                }

                Text {
                  Layout.fillWidth: true
                  Layout.minimumWidth: 0
                  visible: root.previewData && !!root.previewData.synthetic_fallback
                  wrapMode: Text.WordWrap
                  text: strings.t("integrate.syntheticNotice")
                  textFormat: Text.PlainText
                  font.family: root.fontFam
                  font.pixelSize: Style.font.bodySmall
                  color: root.fgDim
                }
              }
            }

            // Friendly drop target hint when idle
            Rectangle {
              Layout.fillWidth: true
              visible: root.previewData === null
              implicitHeight: Style.space(66)
              radius: Style.cornerRadius
              color: root.subtleFill
              border.width: 1
              border.color: root.borderHairline

              RowLayout {
                anchors.centerIn: parent
                width: Math.min(parent.width - Style.space(24), Style.space(520))
                spacing: Style.space(8)
                Item { Layout.fillWidth: true }
                Text {
                  text: "󰇚"
                  textFormat: Text.PlainText
                  font.family: root.fontFam
                  font.pixelSize: Style.font.icon * 1.1
                  color: root.fgDim
                }
                Text {
                  text: strings.t("integrate.dropHint")
                  textFormat: Text.PlainText
                  font.family: root.fontFam
                  font.pixelSize: Style.font.bodySmall
                  color: root.fgDim
                }
                Item { Layout.fillWidth: true }
              }
            }

            // Native Omarchy Toggle rows — clean, readable, zero overflow
            Toggle {
              Layout.fillWidth: true
              label: strings.t("integrate.inPlace")
              description: strings.t("integrate.inPlaceDesc")
              checked: root.addInPlace
              foreground: root.fg
              accent: root.accentCol
              titleSize: Style.font.body
              onClicked: root.addInPlace = !root.addInPlace
            }

            Toggle {
              Layout.fillWidth: true
              label: strings.t("integrate.allowUnverified")
              description: strings.t("integrate.allowUnverifiedDesc")
              checked: root.addAllowUnverified
              foreground: root.fg
              accent: root.accentCol
              titleSize: Style.font.body
              onClicked: root.addAllowUnverified = !root.addAllowUnverified
            }

            RowLayout {
              Layout.fillWidth: true
              Layout.topMargin: Style.space(4)
              spacing: Style.space(8)

              Item { Layout.fillWidth: true }

              Button {
                text: strings.t("editor.cancel")
                bordered: true
                onClicked: {
                  root.previewData = null
                  root.openView("library")
                }
              }

              Button {
                iconText: "󰐕"
                text: strings.t("integrate.confirm")
                bordered: true
                selected: true
                accent: root.accentCol
                foreground: root.accentCol
                enabled: root.addSourceInput.trim().length > 0
                onClicked: {
                  var svc = Store.service()
                  if (svc) {
                    svc.integrateSource(root.addSourceInput.trim(), root.addInPlace, "", root.addAllowUnverified)
                  }
                  root.addSourceInput = ""
                  root.addAllowUnverified = false
                  root.previewData = null
                  root.openView("library")
                }
              }
            }
          }
        }

        // ===================================================================
        // VIEW 3: SETTINGS & MAINTENANCE (DEDICATED SPACIOUS PAGE)
        // ===================================================================
        ColumnLayout {
          Layout.fillWidth: true
          Layout.fillHeight: true
          visible: !root.cliMissing && root.activeView === "settings"
          spacing: Style.space(10)

          Item {
            id: settingsScrollWrap
            Layout.fillWidth: true
            Layout.fillHeight: true

            readonly property bool hasOverflow: settingsFlick.contentHeight > settingsFlick.height + 2

            Flickable {
              id: settingsFlick
              anchors.fill: parent
              contentWidth: width
              contentHeight: settingsPageCol.implicitHeight
              clip: true
              boundsBehavior: Flickable.StopAtBounds

              ColumnLayout {
                id: settingsPageCol
                width: settingsFlick.width - (settingsScrollWrap.hasOverflow ? Style.space(8) : 0)
                spacing: Style.space(10)

                PanelSectionHeader {
                  text: strings.t("settings.generalSection")
                  foreground: root.fg
                }

                RowLayout {
                  Layout.fillWidth: true
                  spacing: Style.space(8)
                  TextField {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    placeholderText: strings.t("settings.dir")
                    text: root.setDir
                    foreground: root.fg
                    accent: root.accentCol
                    onTextChanged: root.setDir = text
                  }
                  TextField {
                    Layout.preferredWidth: Style.space(120)
                    Layout.minimumWidth: Style.space(90)
                    placeholderText: strings.t("settings.interval")
                    text: root.setInterval
                    foreground: root.fg
                    accent: root.accentCol
                    onTextChanged: root.setInterval = text
                  }
                }

                GridLayout {
                  Layout.fillWidth: true
                  columns: 2
                  columnSpacing: Style.space(14)
                  rowSpacing: Style.space(6)

                  RowLayout {
                    Layout.fillWidth: true
                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      elide: Text.ElideRight
                      text: strings.t("settings.autoCheck")
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.bodySmall
                      color: root.fg
                    }
                    ToggleSwitch {
                      checked: root.setAutoCheck
                      onToggled: root.setAutoCheck = !root.setAutoCheck
                    }
                  }

                  RowLayout {
                    Layout.fillWidth: true
                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      elide: Text.ElideRight
                      text: strings.t("settings.notify")
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.bodySmall
                      color: root.fg
                    }
                    ToggleSwitch {
                      checked: root.setNotify
                      onToggled: root.setNotify = !root.setNotify
                    }
                  }

                  RowLayout {
                    Layout.fillWidth: true
                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      elide: Text.ElideRight
                      text: strings.t("settings.keepBackup")
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.bodySmall
                      color: root.fg
                    }
                    ToggleSwitch {
                      checked: root.setKeepBackup
                      onToggled: root.setKeepBackup = !root.setKeepBackup
                    }
                  }

                  RowLayout {
                    Layout.fillWidth: true
                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      elide: Text.ElideRight
                      text: strings.t("settings.symlinks")
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.bodySmall
                      color: root.fg
                    }
                    ToggleSwitch {
                      checked: root.setSymlinks
                      onToggled: root.setSymlinks = !root.setSymlinks
                    }
                  }

                  RowLayout {
                    Layout.fillWidth: true
                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      elide: Text.ElideRight
                      text: strings.t("settings.watchFolder")
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.bodySmall
                      color: root.fg
                    }
                    ToggleSwitch {
                      checked: root.setWatchFolder
                      onToggled: root.setWatchFolder = !root.setWatchFolder
                    }
                  }
                }

                PanelSeparator { Layout.fillWidth: true }

                PanelSectionHeader {
                  text: strings.t("settings.maintenanceSection")
                  foreground: root.fg
                }

                Rectangle {
                  Layout.fillWidth: true
                  implicitHeight: maintRow.implicitHeight + Style.space(16)
                  radius: Style.cornerRadius
                  color: root.subtleFill
                  border.width: 1
                  border.color: root.borderHairline

                  RowLayout {
                    id: maintRow
                    anchors.fill: parent
                    anchors.margins: Style.space(8)
                    spacing: Style.space(8)

                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      elide: Text.ElideRight
                      text: strings.t("settings.storage")
                        .arg(Store.formatBytes(root.appsTotalBytes))
                        .arg(String(root.backupsCount))
                        .arg(Store.formatBytes(root.backupsTotalBytes))
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.bodySmall
                      color: root.fgDim
                    }

                    Button {
                      iconText: "󰁨"
                      iconSize: Style.font.bodySmall
                      text: strings.t("settings.doctor")
                      fontSize: Style.font.bodySmall
                      bordered: true
                      accent: root.accentCol
                      onClicked: {
                        var svc = Store.service()
                        if (svc) svc.runDoctor(true, true)
                      }
                    }

                    Button {
                      visible: root.backupsCount > 0
                      iconText: "󰆴"
                      iconSize: Style.font.bodySmall
                      text: strings.t("settings.clearBackups")
                      fontSize: Style.font.bodySmall
                      foreground: root.urgentCol
                      bordered: true
                      onClicked: {
                        var svc = Store.service()
                        if (svc) svc.cleanupBackups()
                      }
                    }
                  }
                }

                PanelSectionHeader {
                  text: strings.t("settings.backupSection")
                  foreground: root.fg
                }

                Flow {
                  Layout.fillWidth: true
                  spacing: Style.space(8)

                  Button {
                    iconText: "󰈇"
                    iconSize: Style.font.bodySmall
                    text: strings.t("settings.exportLib")
                    fontSize: Style.font.bodySmall
                    bordered: true
                    onClicked: {
                      var svc = Store.service()
                      if (svc) svc.exportLibrary("")
                    }
                  }

                  Button {
                    iconText: "󰈆"
                    iconSize: Style.font.bodySmall
                    text: strings.t("settings.importLib")
                    fontSize: Style.font.bodySmall
                    bordered: true
                    onClicked: root.startFilePick("import", "", "")
                  }

                  Button {
                    iconText: "󰋺"
                    iconSize: Style.font.bodySmall
                    text: strings.t("settings.importLegacy")
                    fontSize: Style.font.bodySmall
                    bordered: true
                    onClicked: {
                      var svc = Store.service()
                      if (svc) svc.syncFolder(true)
                    }
                  }
                }
              }
            }

            EdgeMist {
              anchors.bottom: parent.bottom
              anchors.left: parent.left
              anchors.right: parent.right
              height: Style.space(18)
              edge: "bottom"
              tint: Commons.Color.popups.background
              visible: settingsScrollWrap.hasOverflow && (settingsFlick.contentY + settingsFlick.height) < (settingsFlick.contentHeight - 2)
            }
          }

          RowLayout {
            Layout.fillWidth: true
            spacing: Style.space(8)
            Item { Layout.fillWidth: true }
            Button {
              text: strings.t("editor.cancel")
              bordered: true
              onClicked: root.openView("library")
            }
            Button {
              iconText: "󰄬"
              text: strings.t("settings.save")
              bordered: true
              selected: true
              accent: root.accentCol
              foreground: root.accentCol
              onClicked: {
                var svc = Store.service()
                if (svc) {
                  svc.saveGlobalSettings({
                    appimages_dir: root.setDir.trim(),
                    auto_check_enabled: root.setAutoCheck,
                    check_interval_minutes: parseInt(root.setInterval, 10) || 360,
                    notify_updates: root.setNotify,
                    keep_backup: root.setKeepBackup,
                    create_symlinks: root.setSymlinks,
                    watch_folder: root.setWatchFolder
                  })
                }
                root.openView("library")
              }
            }
          }
        }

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
    syncFromStore()
    unsubscribe = Store.subscribe(syncFromStore)
  }

  Component.onDestruction: {
    if (unsubscribe) unsubscribe()
  }
}
