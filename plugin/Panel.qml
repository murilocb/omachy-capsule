import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import Quickshell.Wayland
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

// Capsule AppImage manager panel for Omarchy.
// All long-running operations run inside Service.qml (surviving panel close);
// Panel.qml provides instant filtering, repo/file integration with native picker,
// global settings & backup cleanup, library export/import, live progress,
// per-app configuration (env, wrapper, autostart, custom icon, favorites),
// and 1-click CLI build/update.
Panel {
  id: root
  moduleName: "io.github.murilocb.capsule"
  ipcTarget: "io.github.murilocb.capsule"
  manageIpc: false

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
  property real appsTotalBytes: 0
  property int backupsCount: 0
  property real backupsTotalBytes: 0
  property bool checking: false
  property bool syncing: false
  property bool cliMissing: false
  property bool cliBuilding: false
  property string cliVersion: ""
  property string expectedVersion: "0.2.0"
  property string noticeText: ""
  property string errorText: ""

  readonly property bool cliOutdated: !cliMissing && cliVersion !== "" && expectedVersion !== "" && cliVersion !== expectedVersion

  // UI view state (never named state/visible/enabled/width/opacity)
  property bool pinned: false
  property string filterQuery: ""
  property int selectedIndex: 0
  property string expandedAppId: ""
  property string confirmRemoveId: ""
  property bool addDrawerOpen: false
  property bool settingsDrawerOpen: false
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

  // Global settings drawer form state
  property string setDir: ""
  property bool setAutoCheck: true
  property string setInterval: "360"
  property bool setNotify: true
  property bool setKeepBackup: true
  property bool setSymlinks: true
  property bool setWatchFolder: true

  // Per-app inline editor form state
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
  readonly property color accentCol: Commons.Color.accent
  readonly property color urgentCol: Commons.Color.urgent
  readonly property color okCol: Commons.Color.accent
  readonly property string fontFam: Style.font.family

  Commons.Translations {
    id: strings
    directory: Qt.resolvedUrl("i18n")
  }

  readonly property var filteredItems: {
    var q = filterQuery.trim().toLowerCase()
    if (!q) return items
    var out = []
    for (var i = 0; i < items.length; i++) {
      var it = items[i]
      var hay = ((it.name || "") + " " + (it.id || "") + " " + (it.categories || "")).toLowerCase()
      if (hay.indexOf(q) !== -1) out.push(it)
    }
    return out
  }

  function syncFromStore() {
    items = Store.data.items || []
    activeJobs = Store.data.activeJobs || {}
    updateCount = Store.data.updateCount || 0
    runningCount = Store.data.runningCount || 0
    appsTotalBytes = Store.data.appsTotalBytes || 0
    backupsCount = Store.data.backupsCount || 0
    backupsTotalBytes = Store.data.backupsTotalBytes || 0
    checking = !!Store.data.checking
    syncing = !!Store.data.syncing
    cliMissing = !!Store.data.cliMissing
    cliBuilding = !!Store.data.cliBuilding
    cliVersion = Store.data.cliVersion || ""
    expectedVersion = Store.data.expectedVersion || "0.2.0"
    noticeText = Store.data.notice || ""
    errorText = Store.data.error || ""
    if (noticeText !== "") noticeClearTimer.restart()
    if (selectedIndex >= filteredItems.length) {
      selectedIndex = Math.max(0, filteredItems.length - 1)
    }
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

  function open(payloadJson) {
    if (payloadJson && typeof payloadJson === "string" && payloadJson.length > 0) {
      try {
        var payload = JSON.parse(payloadJson)
        if (payload && payload.dropPath) {
          addDrawerOpen = true
          settingsDrawerOpen = false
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
      fallbackListProc.command = [capsuleBin, "--json", "list"]
      fallbackListProc.running = true
    }
  }

  function startFilePick(mode, appId, appName) {
    if (pickProc.running) return
    pickStdout = ""
    pickTargetMode = mode
    pickTargetAppId = appId || ""
    pickTargetAppName = appName || ""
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

  function openEditorFor(item) {
    if (expandedAppId === item.id) {
      expandedAppId = ""
      return
    }
    expandedAppId = item.id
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
    if (!svc) return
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
    Qt.callLater(function() {
      var s = Store.service()
      if (!s) return
      s.saveConfig(item.id, item.name, {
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
    })
    expandedAppId = ""
  }

  onOpenedChanged: {
    if (opened) {
      syncFromStore()
      requestRefresh()
      confirmRemoveId = ""
      Qt.callLater(function() { searchField.forceActiveFocus() })
    } else {
      expandedAppId = ""
      confirmRemoveId = ""
    }
  }

  ShellIpc {
    target: root.moduleName
    function open(): void { root.open("{}") }
    function close(): void { root.close() }
    function show(): void { root.open("{}") }
    function hide(): void { root.close() }
    function toggle(): void { root.toggle() }
    function refresh(): string { root.requestRefresh(); return "ok" }
    function list(): string { return JSON.stringify(root.items) }
  }

  Process {
    id: pickProc
    stdout: SplitParser {
      onRead: function(line) { root.pickStdout += line + "\n" }
    }
    onExited: function(code) {
      if (code !== 0) return
      var env = Store.parseEnvelope(root.pickStdout)
      if (!env.ok || !env.data || !env.data.path) return
      var chosen = String(env.data.path)
      if (root.pickTargetMode === "add") {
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
    onTriggered: root.confirmRemoveId = ""
  }

  PanelWindow {
    id: panelWin
    visible: root.opened
    anchors {
      top: !root.pinned
      bottom: !root.pinned
      left: !root.pinned
      right: !root.pinned
    }
    implicitWidth: root.pinned ? card.width + Style.gapsOut * 2 : 0
    implicitHeight: root.pinned ? card.height + Style.gapsOut * 2 : 0
    color: "transparent"
    exclusionMode: ExclusionMode.Ignore

    WlrLayershell.namespace: "io.github.murilocb.capsule"
    WlrLayershell.layer: WlrLayer.Overlay
    WlrLayershell.keyboardFocus: root.opened
      ? (root.pinned ? WlrKeyboardFocus.OnDemand : WlrKeyboardFocus.Exclusive)
      : WlrKeyboardFocus.None

    Rectangle {
      anchors.fill: parent
      visible: !root.pinned
      color: Util.alpha(Commons.Color.background, 0.45)
    }

    MouseArea {
      anchors.fill: parent
      visible: !root.pinned
      acceptedButtons: Qt.AllButtons
      onClicked: root.close()
    }

    BorderSurface {
      id: card
      anchors.centerIn: parent
      width: Math.min(Style.space(500), root.pinned
        ? (panelWin.screen ? panelWin.screen.width : 1920) - Style.gapsOut * 2
        : panelWin.width - Style.gapsOut * 2)
      height: Math.min(
        Math.max(Style.space(220), mainColumn.implicitHeight + card.padding * 2 + Style.space(8)),
        (panelWin.screen ? panelWin.screen.height : 1080) - Style.gapsOut * 4
      )
      color: Commons.Color.popups.background
      borderSpec: Border.surfaceSpec("popups", "border", Commons.Color.popups.border, Math.max(1, Style.space(2)))
      radius: Style.cornerRadius
      padding: Style.spacing.popupPadding

      scale: root.opened ? 1.0 : 0.96
      Behavior on scale {
        NumberAnimation {
          duration: Style.duration(160)
          easing.type: Easing.OutCubic
        }
      }

      MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onClicked: {}
      }

      DropArea {
        anchors.fill: parent
        onEntered: function(drag) {
          drag.accepted = Store.parseDropUrls(drag.urls) !== ""
        }
        onDropped: function(drop) {
          var p = Store.parseDropUrls(drop.urls)
          if (p) {
            root.addDrawerOpen = true
            root.settingsDrawerOpen = false
            root.addSourceInput = p
            root.runPreview(p)
          }
        }
      }

      Keys.onEscapePressed: {
        if (root.expandedAppId !== "") {
          root.expandedAppId = ""
        } else if (root.addDrawerOpen) {
          root.addDrawerOpen = false
        } else if (root.settingsDrawerOpen) {
          root.settingsDrawerOpen = false
        } else {
          root.close()
        }
      }

      ColumnLayout {
        id: mainColumn
        anchors.fill: parent
        anchors.margins: card.padding
        spacing: Style.space(8)

        // ---- Header Row ---------------------------------------------------
        RowLayout {
          Layout.fillWidth: true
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

          Text {
            visible: root.items.length > 0
            text: String(root.items.length)
            textFormat: Text.PlainText
            font.family: root.fontFam
            font.pixelSize: Style.font.bodySmall
            color: root.fgDim
          }

          Item { Layout.fillWidth: true }

          PanelActionButton {
            iconText: "\uf067"
            tooltipText: strings.t("panel.integrate")
            foreground: root.addDrawerOpen ? root.accentCol : root.fg
            hoverColor: root.accentCol
            onClicked: {
              root.addDrawerOpen = !root.addDrawerOpen
              if (root.addDrawerOpen) root.settingsDrawerOpen = false
              root.previewData = null
            }
          }

          PanelActionButton {
            iconText: "\uf021"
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
            iconText: "\uf019"
            tooltipText: root.checking ? strings.t("panel.checking") : strings.t("panel.checkUpdates")
            foreground: root.checking ? root.accentCol : (root.updateCount > 0 ? root.urgentCol : root.fg)
            hoverColor: root.accentCol
            enabled: !root.checking && !root.cliMissing
            onClicked: {
              var svc = Store.service()
              if (svc) svc.checkUpdates("", false)
            }
          }

          PanelActionButton {
            iconText: "\uf013"
            tooltipText: strings.t("panel.settings")
            foreground: root.settingsDrawerOpen ? root.accentCol : root.fg
            hoverColor: root.accentCol
            enabled: !root.cliMissing
            onClicked: {
              root.settingsDrawerOpen = !root.settingsDrawerOpen
              if (root.settingsDrawerOpen) {
                root.addDrawerOpen = false
                root.loadSettingsForm()
              }
            }
          }

          PanelActionButton {
            iconText: root.pinned ? "\uf08d" : "\uf435"
            tooltipText: root.pinned ? strings.t("panel.unpin") : strings.t("panel.pin")
            foreground: root.pinned ? root.accentCol : root.fg
            hoverColor: root.accentCol
            onClicked: root.pinned = !root.pinned
          }

          PanelActionButton {
            iconText: "\uf00d"
            tooltipText: "Close"
            foreground: root.fg
            hoverColor: root.urgentCol
            onClicked: root.close()
          }
        }

        // ---- 1-Click CLI Outdated Banner ----------------------------------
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
            spacing: Style.space(6)

            Text {
              Layout.fillWidth: true
              text: strings.t("panel.outdatedBinaryHint").arg(root.cliVersion).arg(root.expectedVersion)
              textFormat: Text.PlainText
              wrapMode: Text.WordWrap
              font.family: root.fontFam
              font.pixelSize: Style.font.bodySmall
              color: root.fg
            }

            Button {
              text: root.cliBuilding ? strings.t("panel.buildingCli") : strings.t("panel.rebuildCli")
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

        // ---- Search + Update All Bar --------------------------------------
        RowLayout {
          Layout.fillWidth: true
          visible: !root.cliMissing
          spacing: Style.space(6)

          TextField {
            id: searchField
            Layout.fillWidth: true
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
              }
            }
            Keys.onUpPressed: {
              root.selectedIndex = Math.max(0, root.selectedIndex - 1)
            }
            Keys.onReturnPressed: {
              if (root.filteredItems.length > 0 && root.selectedIndex < root.filteredItems.length) {
                var svc = Store.service()
                if (svc) svc.launchApp(root.filteredItems[root.selectedIndex].id, false)
              }
            }
          }

          Button {
            visible: root.updateCount > 0
            text: strings.t("panel.updateAll").arg(String(root.updateCount))
            foreground: root.urgentCol
            accent: root.urgentCol
            bordered: true
            onClicked: {
              var svc = Store.service()
              if (svc) svc.updateAll()
            }
          }
        }

        // ---- Status / Error Banner ----------------------------------------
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
              text: root.errorText !== "" ? root.errorText : root.noticeText
              textFormat: Text.PlainText
              wrapMode: Text.WordWrap
              font.family: root.fontFam
              font.pixelSize: Style.font.bodySmall
              color: root.errorText !== "" ? root.urgentCol : root.fg
            }

            PanelActionButton {
              iconText: "\uf00d"
              foreground: root.fgDim
              onClicked: Store.clearMessages()
            }
          }
        }

        // ---- Global Settings Drawer ---------------------------------------
        Rectangle {
          Layout.fillWidth: true
          visible: root.settingsDrawerOpen && !root.cliMissing
          implicitHeight: settingsCol.implicitHeight + Style.space(16)
          radius: Style.cornerRadius
          color: Util.alpha(root.fg, 0.05)
          border.width: 1
          border.color: Util.alpha(root.fg, 0.14)

          ColumnLayout {
            id: settingsCol
            anchors.fill: parent
            anchors.margins: Style.space(8)
            spacing: Style.space(6)

            Text {
              text: strings.t("settings.title")
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.body
              font.weight: Font.DemiBold
              color: root.accentCol
            }

            RowLayout {
              Layout.fillWidth: true
              spacing: Style.space(6)
              TextField {
                Layout.fillWidth: true
                placeholderText: strings.t("settings.dir")
                text: root.setDir
                foreground: root.fg
                accent: root.accentCol
                onTextChanged: root.setDir = text
              }
              TextField {
                Layout.preferredWidth: Style.space(88)
                placeholderText: strings.t("settings.interval")
                text: root.setInterval
                foreground: root.fg
                accent: root.accentCol
                onTextChanged: root.setInterval = text
              }
            }

            GridLayout {
              Layout.fillWidth: true
              columns: 4
              columnSpacing: Style.space(8)
              rowSpacing: Style.space(4)

              Text {
                text: strings.t("settings.autoCheck")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.bodySmall
                color: root.fgDim
              }
              ToggleSwitch {
                checked: root.setAutoCheck
                onToggled: root.setAutoCheck = !root.setAutoCheck
              }

              Text {
                text: strings.t("settings.notify")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.bodySmall
                color: root.fgDim
              }
              ToggleSwitch {
                checked: root.setNotify
                onToggled: root.setNotify = !root.setNotify
              }

              Text {
                text: strings.t("settings.keepBackup")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.bodySmall
                color: root.fgDim
              }
              ToggleSwitch {
                checked: root.setKeepBackup
                onToggled: root.setKeepBackup = !root.setKeepBackup
              }

              Text {
                text: strings.t("settings.symlinks")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.bodySmall
                color: root.fgDim
              }
              ToggleSwitch {
                checked: root.setSymlinks
                onToggled: root.setSymlinks = !root.setSymlinks
              }

              Text {
                text: strings.t("settings.watchFolder")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.bodySmall
                color: root.fgDim
              }
              ToggleSwitch {
                checked: root.setWatchFolder
                onToggled: root.setWatchFolder = !root.setWatchFolder
              }
            }

            PanelSeparator { Layout.fillWidth: true }

            RowLayout {
              Layout.fillWidth: true
              spacing: Style.space(6)
              Text {
                Layout.fillWidth: true
                text: strings.t("settings.storage")
                  .arg(Store.formatBytes(root.appsTotalBytes))
                  .arg(String(root.backupsCount))
                  .arg(Store.formatBytes(root.backupsTotalBytes))
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.caption
                color: root.fgDim
              }
              Button {
                visible: root.backupsCount > 0
                text: strings.t("settings.clearBackups")
                foreground: root.urgentCol
                bordered: true
                onClicked: {
                  var svc = Store.service()
                  if (svc) svc.cleanupBackups()
                }
              }
            }

            RowLayout {
              Layout.fillWidth: true
              spacing: Style.space(6)

              Button {
                text: strings.t("settings.exportLib")
                bordered: true
                onClicked: {
                  var svc = Store.service()
                  if (svc) svc.exportLibrary("")
                }
              }
              Button {
                text: strings.t("settings.importLib")
                bordered: true
                onClicked: root.startFilePick("import", "", "")
              }
              Button {
                text: strings.t("settings.importLegacy")
                onClicked: {
                  var svc = Store.service()
                  if (svc) svc.syncFolder(true)
                }
              }
            }

            RowLayout {
              Layout.fillWidth: true
              spacing: Style.space(6)
              Item { Layout.fillWidth: true }
              Button {
                text: strings.t("editor.cancel")
                onClicked: root.settingsDrawerOpen = false
              }
              Button {
                text: strings.t("settings.save")
                bordered: true
                accent: root.accentCol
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
                  root.settingsDrawerOpen = false
                }
              }
            }
          }
        }

        // ---- Add / Integrate Drawer (Local File, HTTPS URL, or GitHub/GitLab/Codeberg Repo)
        Rectangle {
          Layout.fillWidth: true
          visible: root.addDrawerOpen && !root.cliMissing
          implicitHeight: addCol.implicitHeight + Style.space(14)
          radius: Style.cornerRadius
          color: Util.alpha(root.fg, 0.05)
          border.width: 1
          border.color: Util.alpha(root.fg, 0.14)

          ColumnLayout {
            id: addCol
            anchors.fill: parent
            anchors.margins: Style.space(8)
            spacing: Style.space(6)

            Text {
              text: strings.t("integrate.title")
              textFormat: Text.PlainText
              font.family: root.fontFam
              font.pixelSize: Style.font.body
              font.weight: Font.Medium
              color: root.fg
            }

            RowLayout {
              Layout.fillWidth: true
              spacing: Style.space(4)

              TextField {
                Layout.fillWidth: true
                placeholderText: strings.t("integrate.placeholder")
                text: root.addSourceInput
                foreground: root.fg
                accent: root.accentCol
                onTextChanged: root.addSourceInput = text
                onAccepted: root.runPreview(text)
              }

              Button {
                text: strings.t("integrate.browse")
                bordered: true
                onClicked: root.startFilePick("add", "", "")
              }

              Button {
                text: strings.t("integrate.preview")
                bordered: true
                enabled: root.addSourceInput.trim().length > 0 && !root.previewLoading
                onClicked: root.runPreview(root.addSourceInput)
              }
            }

            // Preview summary card (supports both local AppImage and resolved GitHub/GitLab/Codeberg release)
            ColumnLayout {
              Layout.fillWidth: true
              visible: root.previewData !== null
              spacing: Style.space(3)

              Text {
                Layout.fillWidth: true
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
                elide: Text.ElideRight
                font.family: root.fontFam
                font.pixelSize: Style.font.bodySmall
                color: root.accentCol
              }

              Text {
                Layout.fillWidth: true
                visible: root.previewData && !!root.previewData.synthetic_fallback
                text: strings.t("integrate.syntheticNotice")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                font.family: root.fontFam
                font.pixelSize: Style.font.bodySmall
                color: root.fgDim
              }
            }

            RowLayout {
              Layout.fillWidth: true
              spacing: Style.space(6)

              Text {
                text: strings.t("integrate.inPlace")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.caption
                color: root.fgDim
              }
              ToggleSwitch {
                checked: root.addInPlace
                onToggled: root.addInPlace = !root.addInPlace
              }

              Text {
                text: strings.t("integrate.allowUnverified")
                textFormat: Text.PlainText
                font.family: root.fontFam
                font.pixelSize: Style.font.caption
                color: root.fgDim
              }
              ToggleSwitch {
                checked: root.addAllowUnverified
                onToggled: root.addAllowUnverified = !root.addAllowUnverified
              }

              Item { Layout.fillWidth: true }

              Button {
                text: strings.t("editor.cancel")
                onClicked: {
                  root.addDrawerOpen = false
                  root.previewData = null
                }
              }

              Button {
                text: strings.t("integrate.confirm")
                bordered: true
                accent: root.accentCol
                enabled: root.addSourceInput.trim().length > 0
                onClicked: {
                  var svc = Store.service()
                  if (svc) {
                    svc.integrateSource(root.addSourceInput.trim(), root.addInPlace, "", root.addAllowUnverified)
                  }
                  root.addDrawerOpen = false
                  root.addSourceInput = ""
                  root.addAllowUnverified = false
                  root.previewData = null
                }
              }
            }
          }
        }

        PanelSeparator {
          Layout.fillWidth: true
        }

        // ---- Empty / Missing CLI States (with 1-click Build & Install CLI button!)
        ColumnLayout {
          Layout.fillWidth: true
          Layout.topMargin: Style.space(14)
          Layout.bottomMargin: Style.space(14)
          visible: root.cliMissing || root.filteredItems.length === 0
          spacing: Style.space(8)

          Text {
            Layout.alignment: Qt.AlignHCenter
            text: root.cliMissing
              ? strings.t("panel.missingBinaryTitle")
              : (root.items.length === 0 ? strings.t("panel.emptyTitle") : strings.t("panel.noMatches"))
            textFormat: Text.PlainText
            font.family: root.fontFam
            font.pixelSize: Style.font.body
            font.weight: Font.Medium
            color: root.fg
          }

          Text {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            visible: root.cliMissing || root.items.length === 0
            text: root.cliMissing
              ? strings.t("panel.missingBinaryHint")
              : strings.t("panel.emptyHint")
            textFormat: Text.PlainText
            font.family: root.fontFam
            font.pixelSize: Style.font.bodySmall
            color: root.fgDim
          }

          Button {
            Layout.alignment: Qt.AlignHCenter
            visible: root.cliMissing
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

        // ---- AppImage List ------------------------------------------------
        Flickable {
          id: listFlick
          Layout.fillWidth: true
          Layout.preferredHeight: Math.min(listColumn.implicitHeight, Style.space(420))
          Layout.maximumHeight: Style.space(460)
          visible: !root.cliMissing && root.filteredItems.length > 0
          contentWidth: width
          contentHeight: listColumn.implicitHeight
          clip: true
          boundsBehavior: Flickable.StopAtBounds

          Column {
            id: listColumn
            width: listFlick.width
            spacing: Style.space(5)

            Repeater {
              model: root.filteredItems

              delegate: Rectangle {
                id: rowCard
                required property var modelData
                required property int index

                readonly property var job: root.activeJobs[modelData.id] || null
                readonly property bool isExpanded: root.expandedAppId === modelData.id
                readonly property bool isSelected: root.selectedIndex === index
                readonly property bool confirmingRemove: root.confirmRemoveId === modelData.id

                width: listColumn.width
                implicitHeight: rowCol.implicitHeight + Style.space(12)
                radius: Style.cornerRadius
                color: isSelected
                  ? Util.alpha(root.accentCol, 0.12)
                  : (rowMouse.containsMouse ? Util.alpha(root.fg, 0.07) : Util.alpha(root.fg, 0.03))
                border.width: 1
                border.color: isSelected
                  ? Util.alpha(root.accentCol, 0.45)
                  : Util.alpha(root.fg, 0.1)

                Behavior on color {
                  ColorAnimation {
                    duration: Style.duration(120)
                    easing.type: Easing.OutCubic
                  }
                }

                ColumnLayout {
                  id: rowCol
                  anchors.left: parent.left
                  anchors.right: parent.right
                  anchors.top: parent.top
                  anchors.margins: Style.space(6)
                  spacing: Style.space(5)

                  RowLayout {
                    Layout.fillWidth: true
                    spacing: Style.space(6)

                    // Clickable main info region -> Launch / Focus Hyprland window
                    Item {
                      Layout.fillWidth: true
                      implicitHeight: infoRow.implicitHeight

                      MouseArea {
                        id: rowMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onEntered: root.selectedIndex = rowCard.index
                        onClicked: function(ev) {
                          var svc = Store.service()
                          if (svc) svc.launchApp(modelData.id, (ev.modifiers & Qt.ShiftModifier) !== 0)
                        }
                      }

                      RowLayout {
                        id: infoRow
                        anchors.fill: parent
                        spacing: Style.space(8)

                        // App icon (sanitized PNG/SVG from Capsule state dir)
                        Item {
                          Layout.preferredWidth: Style.space(28)
                          Layout.preferredHeight: Style.space(28)

                          Image {
                            id: appIcon
                            anchors.fill: parent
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
                            visible: !appIcon.visible
                            text: "\uf487"
                            textFormat: Text.PlainText
                            font.family: root.fontFam
                            font.pixelSize: Style.font.icon * 1.1
                            color: root.fgDim
                          }

                          Rectangle {
                            visible: !!modelData.running
                            width: Style.space(8)
                            height: Style.space(8)
                            radius: width / 2
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            color: root.okCol
                            border.width: 1
                            border.color: Commons.Color.popups.background
                          }
                        }

                        ColumnLayout {
                          Layout.fillWidth: true
                          spacing: Style.space(1)

                          RowLayout {
                            Layout.fillWidth: true
                            spacing: Style.space(6)

                            Text {
                              Layout.maximumWidth: Style.space(175)
                              text: modelData.name || modelData.id
                              textFormat: Text.PlainText
                              elide: Text.ElideRight
                              font.family: root.fontFam
                              font.pixelSize: Style.font.body
                              font.weight: Font.Medium
                              color: modelData.file_exists === false ? root.urgentCol : root.fg
                            }

                            Text {
                              visible: !!modelData.version
                              text: modelData.version || ""
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              color: root.fgDim
                            }

                            Text {
                              visible: !!modelData.update_available
                              text: "→ " + ((modelData.update_source && modelData.update_source.available_version) || "")
                              textFormat: Text.PlainText
                              font.family: root.fontFam
                              font.pixelSize: Style.font.caption
                              font.weight: Font.DemiBold
                              color: root.urgentCol
                            }
                          }

                          Text {
                            Layout.fillWidth: true
                            text: {
                              var parts = []
                              if (modelData.running) parts.push(strings.t("row.running"))
                              if (modelData.format) parts.push(modelData.format.replace("type2-", ""))
                              var sz = Store.formatBytes(modelData.size_bytes)
                              if (sz && sz !== "0 B") parts.push(sz)
                              if (modelData.launch_profile && modelData.launch_profile.autostart) parts.push("autostart")
                              if (modelData.file_exists === false) parts.push(strings.t("row.missingFile"))
                              return parts.join(" · ")
                            }
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            font.family: root.fontFam
                            font.pixelSize: Style.font.caption
                            color: modelData.running ? root.okCol : root.fgDim
                          }
                        }
                      }
                    }

                    // Inline action buttons
                    RowLayout {
                      spacing: Style.space(2)

                      PanelActionButton {
                        iconText: modelData.favorite ? "\uf005" : "\uf006"
                        tooltipText: strings.t("row.favorite")
                        foreground: modelData.favorite ? root.accentCol : root.fgDim
                        hoverColor: root.accentCol
                        onClicked: {
                          var svc = Store.service()
                          if (svc) svc.toggleFavorite(modelData.id, modelData.name, !modelData.favorite)
                        }
                      }

                      PanelActionButton {
                        visible: !!modelData.running
                        iconText: "\uf04d"
                        tooltipText: strings.t("row.quit")
                        foreground: root.fgDim
                        hoverColor: root.urgentCol
                        onClicked: {
                          var svc = Store.service()
                          if (svc) svc.quitApp(modelData.id, modelData.name)
                        }
                      }

                      PanelActionButton {
                        visible: !!modelData.update_available && !rowCard.job
                        iconText: "\uf019"
                        tooltipText: strings.t("row.update")
                        foreground: root.urgentCol
                        hoverColor: root.urgentCol
                        onClicked: {
                          var svc = Store.service()
                          var allowUnv = modelData.update_source ? !!modelData.update_source.allow_unverified : false
                          if (svc) svc.queueUpdate(modelData.id, allowUnv)
                        }
                      }

                      PanelActionButton {
                        visible: !!modelData.can_rollback && !rowCard.job
                        iconText: "\uf0e2"
                        tooltipText: strings.t("row.rollback")
                        foreground: root.fgDim
                        hoverColor: root.accentCol
                        onClicked: {
                          var svc = Store.service()
                          if (svc) svc.rollbackApp(modelData.id, modelData.name)
                        }
                      }

                      PanelActionButton {
                        iconText: "\uf07c"
                        tooltipText: strings.t("row.openFolder")
                        foreground: root.fgDim
                        hoverColor: root.accentCol
                        onClicked: {
                          var svc = Store.service()
                          if (svc) svc.openFolder(modelData.file_path)
                        }
                      }

                      PanelActionButton {
                        iconText: "\uf013"
                        tooltipText: strings.t("row.settings")
                        foreground: rowCard.isExpanded ? root.accentCol : root.fgDim
                        hoverColor: root.accentCol
                        onClicked: root.openEditorFor(modelData)
                      }

                      PanelActionButton {
                        iconText: rowCard.confirmingRemove ? "\uf00c" : "\uf1f8"
                        tooltipText: rowCard.confirmingRemove ? strings.t("row.confirmRemove") : strings.t("row.remove")
                        foreground: rowCard.confirmingRemove ? root.urgentCol : root.fgDim
                        hoverColor: root.urgentCol
                        onClicked: {
                          if (!rowCard.confirmingRemove) {
                            root.confirmRemoveId = modelData.id
                            confirmResetTimer.restart()
                          } else {
                            root.confirmRemoveId = ""
                            var svc = Store.service()
                            if (svc) svc.removeApp(modelData.id, modelData.name, true)
                          }
                        }
                      }
                    }
                  }

                  // Live NDJSON update progress bar
                  ColumnLayout {
                    Layout.fillWidth: true
                    visible: rowCard.job !== null
                    spacing: Style.space(3)

                    RowLayout {
                      Layout.fillWidth: true
                      Text {
                        Layout.fillWidth: true
                        text: rowCard.job
                          ? (rowCard.job.message || strings.t("row.updating").arg(String(rowCard.job.percent || 0)))
                          : ""
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.caption
                        color: root.accentCol
                      }
                      Text {
                        visible: rowCard.job && !!rowCard.job.usedDelta
                        text: strings.t("row.delta")
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.caption
                        color: root.okCol
                      }
                      Text {
                        text: rowCard.job ? (String(rowCard.job.percent || 0) + "%") : ""
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.caption
                        color: root.fgDim
                      }
                    }

                    Rectangle {
                      Layout.fillWidth: true
                      height: Style.space(4)
                      radius: height / 2
                      color: Util.alpha(root.fg, 0.12)

                      Rectangle {
                        height: parent.height
                        radius: parent.radius
                        color: root.accentCol
                        width: parent.width * Math.max(0.03, Math.min(1.0, (rowCard.job ? (rowCard.job.percent || 0) : 0) / 100.0))
                        Behavior on width {
                          NumberAnimation {
                            duration: Style.duration(140)
                            easing.type: Easing.OutCubic
                          }
                        }
                      }
                    }
                  }

                  // Inline per-app settings drawer (Update Source + Launch Profile + Custom Icon + Wrapper + Autostart)
                  ColumnLayout {
                    Layout.fillWidth: true
                    visible: rowCard.isExpanded
                    spacing: Style.space(6)

                    PanelSeparator { Layout.fillWidth: true }

                    Text {
                      text: strings.t("editor.sourceSection")
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.bodySmall
                      font.weight: Font.DemiBold
                      color: root.accentCol
                    }

                    RowLayout {
                      Layout.fillWidth: true
                      spacing: Style.space(4)
                      Repeater {
                        model: ["github", "gitlab", "codeberg", "zsync", "static"]
                        delegate: Button {
                          required property string modelData
                          text: modelData
                          selected: root.editKind === modelData
                          bordered: true
                          onClicked: root.editKind = modelData
                        }
                      }
                    }

                    TextField {
                      Layout.fillWidth: true
                      visible: root.editKind === "github" || root.editKind === "gitlab" || root.editKind === "codeberg" || root.editKind === "forgejo"
                      placeholderText: strings.t("editor.repo")
                      text: root.editRepo
                      foreground: root.fg
                      accent: root.accentCol
                      onTextChanged: root.editRepo = text
                    }

                    TextField {
                      Layout.fillWidth: true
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
                        placeholderText: strings.t("editor.glob")
                        text: root.editGlob
                        foreground: root.fg
                        accent: root.accentCol
                        onTextChanged: root.editGlob = text
                      }

                      TextField {
                        Layout.fillWidth: true
                        placeholderText: strings.t("editor.tagPrefix")
                        text: root.editTagPrefix
                        foreground: root.fg
                        accent: root.accentCol
                        onTextChanged: root.editTagPrefix = text
                      }
                    }

                    RowLayout {
                      Layout.fillWidth: true
                      spacing: Style.space(10)

                      Text {
                        text: strings.t("editor.prereleases")
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.bodySmall
                        color: root.fgDim
                      }
                      ToggleSwitch {
                        checked: root.editPrereleases
                        onToggled: root.editPrereleases = !root.editPrereleases
                      }

                      Item { Layout.fillWidth: true }

                      Text {
                        text: strings.t("editor.allowUnverified")
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.bodySmall
                        color: root.fgDim
                      }
                      ToggleSwitch {
                        checked: root.editAllowUnverified
                        onToggled: root.editAllowUnverified = !root.editAllowUnverified
                      }
                    }

                    Text {
                      text: strings.t("editor.launchSection")
                      textFormat: Text.PlainText
                      font.family: root.fontFam
                      font.pixelSize: Style.font.bodySmall
                      font.weight: Font.DemiBold
                      color: root.accentCol
                    }

                    TextField {
                      Layout.fillWidth: true
                      placeholderText: strings.t("editor.args")
                      text: root.editArgs
                      foreground: root.fg
                      accent: root.accentCol
                      onTextChanged: root.editArgs = text
                    }

                    TextField {
                      Layout.fillWidth: true
                      placeholderText: strings.t("editor.env")
                      text: root.editEnvText
                      foreground: root.fg
                      accent: root.accentCol
                      onTextChanged: root.editEnvText = text
                    }

                    TextField {
                      Layout.fillWidth: true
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
                        placeholderText: strings.t("editor.hidpi")
                        text: root.editHidpi
                        foreground: root.fg
                        accent: root.accentCol
                        onTextChanged: root.editHidpi = text
                      }
                      TextField {
                        Layout.fillWidth: true
                        placeholderText: strings.t("editor.wayland")
                        text: root.editWayland
                        foreground: root.fg
                        accent: root.accentCol
                        onTextChanged: root.editWayland = text
                      }
                    }

                    GridLayout {
                      Layout.fillWidth: true
                      columns: 4
                      columnSpacing: Style.space(8)
                      rowSpacing: Style.space(4)

                      Text {
                        text: strings.t("editor.gamemode")
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.bodySmall
                        color: root.fgDim
                      }
                      ToggleSwitch {
                        checked: root.editGamemode
                        onToggled: root.editGamemode = !root.editGamemode
                      }

                      Text {
                        text: strings.t("editor.mangohud")
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.bodySmall
                        color: root.fgDim
                      }
                      ToggleSwitch {
                        checked: root.editMangohud
                        onToggled: root.editMangohud = !root.editMangohud
                      }

                      Text {
                        text: strings.t("editor.sandbox")
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.bodySmall
                        color: root.fgDim
                      }
                      ToggleSwitch {
                        checked: root.editSandbox
                        onToggled: root.editSandbox = !root.editSandbox
                      }

                      Text {
                        text: strings.t("editor.extractAndRun")
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.bodySmall
                        color: root.fgDim
                      }
                      ToggleSwitch {
                        checked: root.editExtractAndRun
                        onToggled: root.editExtractAndRun = !root.editExtractAndRun
                      }

                      Text {
                        text: strings.t("editor.autostart")
                        textFormat: Text.PlainText
                        font.family: root.fontFam
                        font.pixelSize: Style.font.bodySmall
                        color: root.fgDim
                      }
                      ToggleSwitch {
                        checked: root.editAutostart
                        onToggled: root.editAutostart = !root.editAutostart
                      }
                    }

                    RowLayout {
                      Layout.fillWidth: true
                      spacing: Style.space(6)

                      Button {
                        text: strings.t("editor.chooseIcon")
                        bordered: true
                        onClicked: root.startFilePick("icon", rowCard.modelData.id, rowCard.modelData.name)
                      }

                      Button {
                        visible: !!rowCard.modelData.update_source
                        text: strings.t("editor.clearSource")
                        foreground: root.urgentCol
                        onClicked: {
                          var svc = Store.service()
                          if (svc) svc.saveSource(rowCard.modelData.id, rowCard.modelData.name, { clear: true })
                          root.expandedAppId = ""
                        }
                      }

                      Item { Layout.fillWidth: true }

                      Button {
                        text: strings.t("editor.cancel")
                        onClicked: root.expandedAppId = ""
                      }

                      Button {
                        text: strings.t("editor.save")
                        bordered: true
                        accent: root.accentCol
                        onClicked: root.saveEditor(rowCard.modelData)
                      }
                    }
                  }
                }
              }
            }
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
