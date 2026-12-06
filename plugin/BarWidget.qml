import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

// Bar widget for Capsule: crisp package glyph + installed AppImage count,
// urgent tint when updates are ready, and DropArea for .AppImage files.
BarWidget {
  id: root
  moduleName: "io.github.murilocb.capsule"

  property int installedCount: 0
  property int updateCount: 0
  property int runningCount: 0
  property bool hasActiveJob: false
  property bool popoutSwitchClosing: false
  property var unsubscribe: null
  property string probeStdout: ""

  readonly property bool dropHover: dropArea.containsDrag
  readonly property string homeDir: Quickshell.env("HOME") || ""
  readonly property string capsuleBin: homeDir + "/.local/bin/capsule"

  Commons.Translations {
    id: strings
    directory: Qt.resolvedUrl("i18n")
  }

  function shellHost() {
    return bar && bar.shell ? bar.shell : null
  }

  readonly property bool opened: {
    var host = shellHost()
    return host && typeof host.isPluginOpen === "function"
      ? host.isPluginOpen(moduleName) === true
      : false
  }

  function open() {
    var host = shellHost()
    if (host) host.summon(moduleName, "{}")
  }

  function close() {
    var host = shellHost()
    if (host) host.hide(moduleName)
  }

  function togglePanel() {
    var host = shellHost()
    if (host) host.toggle(moduleName, "{}")
  }

  function closeForPopoutSwitch() {
    popoutSwitchClosing = true
    close()
    Qt.callLater(function() { root.popoutSwitchClosing = false })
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
      var host = root.shellHost()
      if (host) {
        host.summon(root.moduleName, JSON.stringify({ dropPath: candidate }))
      }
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
      probeProc.command = [capsuleBin, "--json", "list"]
      probeProc.running = true
    }
  }

  Component.onDestruction: {
    if (unsubscribe) unsubscribe()
  }
}
