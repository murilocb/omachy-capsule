import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

// Bar widget for Capsule: crisp package glyph + installed AppImage count,
// warning tint when updates are ready, drag-and-drop .AppImage preview,
// and host for the bar-anchored KeyboardPanel (Panel.qml).
BarWidget {
  id: root
  moduleName: "io.github.murilocb.capsule"

  property bool countReady: false
  property bool cliMissing: false
  property int installedCount: 0
  property int updateCount: 0
  property int runningCount: 0
  property bool hasActiveJob: false
  property var unsubscribe: null
  property string probeStdout: ""

  readonly property bool dropHover: dropArea.containsDrag
  readonly property string homeDir: Quickshell.env("HOME") || ""
  readonly property string capsuleBin: homeDir + "/.local/bin/capsule"

  Commons.Translations {
    id: strings
    directory: Qt.resolvedUrl("i18n")
  }

  // ---- Anchored KeyboardPanel host contract (matches omarchy.clock) -------
  readonly property bool opened: panelLoader.item ? panelLoader.item.opened === true : false
  readonly property bool popoutSwitchClosing: panelLoader.item ? panelLoader.item.popoutSwitchClosing === true : false

  function open(payloadJson) {
    panelLoader.active = true
    if (panelLoader.item) panelLoader.item.open(payloadJson || "{}")
  }

  function close() {
    if (panelLoader.item) panelLoader.item.close()
  }

  function togglePanel() {
    if (root.opened) root.close()
    else root.open("{}")
  }

  function closeForPopoutSwitch() {
    if (panelLoader.item && panelLoader.item.closeForPopoutSwitch) {
      panelLoader.item.closeForPopoutSwitch()
    } else {
      close()
    }
  }

  function injectPanel() {
    var target = panelLoader.item
    if (!target) return
    if ("bar" in target) target.bar = root.bar
    if ("settings" in target) target.settings = root.settings
    if ("anchorItem" in target) target.anchorItem = button
    if ("hostWidget" in target) target.hostWidget = root
    if ("manifest" in target && root.manifest) target.manifest = root.manifest
  }

  function syncFromStore() {
    countReady = Store.data.countReady !== undefined
      ? !!Store.data.countReady
      : (Store.data.installedCount > 0 || (Store.data.items && Store.data.items.length > 0))
    cliMissing = Store.data.cliMissing
    if (Store.service()) fallbackTimer.stop()
    else if (!fallbackTimer.running && !probeProc.running && !probeExecutable.running) fallbackTimer.start()
    installedCount = Store.data.installedCount
    updateCount = Store.data.updateCount
    runningCount = Store.data.runningCount
    var jobs = Store.data.activeJobs || {}
    hasActiveJob = Object.keys(jobs).length > 0
  }

  readonly property color baseFg: bar && bar.barForeground ? bar.barForeground : Commons.Color.foreground
  readonly property color baseWarning: Commons.Color.warning
  readonly property string barFontFamily: bar && bar.fontFamily ? bar.fontFamily : Style.font.family

  readonly property color glyphColor: dropHover
    ? Commons.Color.accent
    : (updateCount > 0 ? baseWarning : (hasActiveJob ? Commons.Color.accent : baseFg))

  readonly property string tooltipLabel: {
    if (dropHover) return strings.t("bar.dropHint")
    if (cliMissing) return strings.t("panel.missingBinaryTitle")
    if (!countReady) return strings.t("bar.loading")
    var base = strings.tn("bar.tooltip", installedCount)
      .arg(Commons.I18n.formatNumber(installedCount))
    if (updateCount > 0) {
      return base + " " + strings.tn("bar.updatesSuffix", updateCount)
        .arg(Commons.I18n.formatNumber(updateCount))
    }
    return base
  }

  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  onBarChanged: injectPanel()
  onSettingsChanged: injectPanel()

  Loader {
    id: panelLoader
    active: false
    asynchronous: false
    source: Qt.resolvedUrl("Panel.qml")
    visible: false
    onLoaded: {
      root.injectPanel()
      Qt.callLater(root.injectPanel)
    }
  }

  ShellIpc {
    target: "io.github.murilocb.capsule"

    function open(): void { root.open("{}") }
    function close(): void { root.close() }
    function show(): void { root.open("{}") }
    function hide(): void { root.close() }
    function toggle(): void { root.togglePanel() }
    function refresh(): string {
      if (panelLoader.item && panelLoader.item.requestRefresh) panelLoader.item.requestRefresh()
      else {
        var svc = Store.service()
        if (svc) svc.refreshList()
        else fallbackTimer.restart()
      }
      return "ok"
    }
    function list(): string { return JSON.stringify(Store.data.items || []) }
  }

  WidgetButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    fixedWidth: root.vertical ? -1 : Math.max(Style.bar.iconSlot, contentRow.implicitWidth + Style.space(12))
    fixedHeight: root.vertical ? contentRow.implicitHeight + Style.space(8) : -1
    active: root.opened || root.updateCount > 0
    activeColor: root.updateCount > 0 ? root.baseWarning : Commons.Color.accent
    useActiveColor: root.updateCount > 0
    hasVisualContent: true
    tooltipText: root.tooltipLabel
    onPressed: function(mouseButton) {
      if (mouseButton === Qt.LeftButton) {
        root.togglePanel()
      } else if (mouseButton === Qt.MiddleButton) {
        var svc = Store.service()
        if (svc) svc.checkUpdates("", false)
      }
    }

    Grid {
      id: contentRow
      columns: root.vertical ? 1 : 2
      horizontalItemAlignment: Grid.AlignHCenter
      verticalItemAlignment: Grid.AlignVCenter
      anchors.centerIn: parent
      spacing: Style.space(4)

      Text {
        text: "\uf487"
        textFormat: Text.PlainText
        font.family: root.barFontFamily
        font.pixelSize: Style.font.icon
        color: root.glyphColor
      }

      Text {
        text: {
          if (root.cliMissing) return "!"
          if (!root.countReady) return "…"
          var total = String(root.installedCount)
          if (root.updateCount === 0) return total
          return total + (root.vertical ? "\n" : "·") + String(root.updateCount)
        }
        horizontalAlignment: Text.AlignHCenter
        textFormat: Text.PlainText
        font.family: root.barFontFamily
        font.pixelSize: root.vertical ? Style.font.caption : Style.font.body
        color: root.glyphColor
      }
    }
  }

  DropArea {
    id: dropArea
    anchors.fill: parent
    onEntered: function(drag) {
      var candidate = Store.parseDropUrls(drag.urls)
      drag.accepted = candidate !== ""
    }
    onDropped: function(drop) {
      var candidate = Store.parseDropUrls(drop.urls)
      if (!candidate) return
      root.open(JSON.stringify({ dropPath: candidate }))
    }
  }

  // A widget may be created before the service or outlive it on shell reload.
  Timer {
    id: fallbackTimer
    interval: 300
    onTriggered: if (!Store.service() && !probeExecutable.running && !probeProc.running) probeExecutable.running = true
  }

  Process {
    id: probeExecutable
    command: ["/usr/bin/test", "-x", root.capsuleBin]
    onExited: function(code) {
      if (Store.service()) return
      if (code !== 0) {
        Store.setCliMissing(true)
        fallbackTimer.interval = 30000
        fallbackTimer.restart()
      } else if (!probeProc.running) {
        root.probeStdout = ""
        probeProc.inFlight = true
        probeProc.running = true
      }
    }
  }

  Process {
    id: probeProc
    property bool inFlight: false
    command: [root.capsuleBin, "--json", "status", "--brief"]
    stdout: SplitParser {
      onRead: function(line) { root.probeStdout += line + "\n" }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        root.probeStdout = ""
        if (!Store.service()) {
          Store.setCliMissing(true)
          fallbackTimer.interval = 30000
          fallbackTimer.restart()
        }
      }
    }
    onExited: function(code) {
      inFlight = false
      if (Store.service()) return
      var env = Store.parseEnvelope(root.probeStdout)
      if (code === 0 && env.ok && env.data && Number.isInteger(env.data.total)) {
        Store.setStatusMeta(env.data)
        fallbackTimer.interval = 30000
      } else fallbackTimer.interval = Math.min(30000, fallbackTimer.interval * 2)
      fallbackTimer.restart()
    }
  }

  Component.onCompleted: {
    syncFromStore()
    unsubscribe = Store.subscribe(syncFromStore)
  }

  Component.onDestruction: {
    probeProc.inFlight = false
    probeProc.running = false
    probeExecutable.running = false
    if (unsubscribe) unsubscribe()
  }
}
