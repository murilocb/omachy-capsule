import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

// Bar widget for Capsule: crisp package glyph + installed AppImage count,
// urgent tint when updates are ready, drag-and-drop .AppImage preview,
// and host for the bar-anchored KeyboardPanel (Panel.qml).
BarWidget {
  id: root
  moduleName: "io.github.murilocb.capsule"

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
    if (panelLoader.item) panelLoader.item.open(payloadJson || "{}")
  }

  function close() {
    if (panelLoader.item) panelLoader.item.close()
  }

  function togglePanel() {
    if (panelLoader.item) panelLoader.item.toggle()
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
    installedCount = Store.data.installedCount
    updateCount = Store.data.updateCount
    runningCount = Store.data.runningCount
    var jobs = Store.data.activeJobs || {}
    hasActiveJob = Object.keys(jobs).length > 0
  }

  readonly property color baseFg: bar && bar.barForeground ? bar.barForeground : Commons.Color.foreground
  readonly property color baseUrgent: bar && bar.urgent ? bar.urgent : Commons.Color.urgent
  readonly property string barFontFamily: bar && bar.fontFamily ? bar.fontFamily : Style.font.family

  readonly property color glyphColor: dropHover
    ? Commons.Color.accent
    : (updateCount > 0 ? baseUrgent : (hasActiveJob ? Commons.Color.accent : baseFg))

  readonly property string tooltipLabel: {
    if (dropHover) return strings.t("bar.dropHint")
    if (updateCount > 0) {
      return strings.tn("bar.tooltipUpdates", updateCount)
        .arg(Commons.I18n.formatNumber(installedCount))
        .arg(Commons.I18n.formatNumber(updateCount))
    }
    return strings.tn("bar.tooltip", installedCount)
      .arg(Commons.I18n.formatNumber(installedCount))
  }

  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  onBarChanged: injectPanel()
  onSettingsChanged: injectPanel()

  Loader {
    id: panelLoader
    active: true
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
        if (svc) { svc.refreshList(); svc.refreshStatus() }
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
    active: root.opened || root.updateCount > 0
    activeColor: root.updateCount > 0 ? root.baseUrgent : Commons.Color.accent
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

    Row {
      id: contentRow
      anchors.centerIn: parent
      spacing: Style.space(4)

      Text {
        anchors.verticalCenter: parent.verticalCenter
        text: "\uf487"
        textFormat: Text.PlainText
        font.family: root.barFontFamily
        font.pixelSize: Style.font.icon
        color: root.glyphColor
      }

      Text {
        anchors.verticalCenter: parent.verticalCenter
        visible: root.installedCount > 0 || root.updateCount > 0
        text: root.updateCount > 0
          ? String(root.installedCount) + "·" + String(root.updateCount)
          : String(root.installedCount)
        textFormat: Text.PlainText
        font.family: root.barFontFamily
        font.pixelSize: Style.font.body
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

  // Fallback one-shot probe if BarWidget loads before/without Service.qml
  Process {
    id: probeProc
    stdout: SplitParser {
      onRead: function(line) { root.probeStdout += line + "\n" }
    }
    onExited: function(code) {
      if (code === 0) {
        var env = Store.parseEnvelope(root.probeStdout)
        if (env.ok && Array.isArray(env.data)) Store.setItems(env.data)
      }
    }
  }

  Component.onCompleted: {
    syncFromStore()
    unsubscribe = Store.subscribe(syncFromStore)
    if (!Store.service() && Store.data.items.length === 0) {
      probeStdout = ""
      probeProc.command = [capsuleBin, "--json", "list", "--all"]
      probeProc.running = true
    }
  }

  Component.onDestruction: {
    if (unsubscribe) unsubscribe()
  }
}
