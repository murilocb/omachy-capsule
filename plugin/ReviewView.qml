import QtQuick
import QtQuick.Layouts
import Quickshell.Io
import qs.Commons
import qs.Ui
import "lib/Store.js" as Store

ColumnLayout {
  id: page
  required property var host
  required property var catalog
  property bool importing: false
  property string target: ""
  property string displayName: ""
  property string output: ""
  property string errTail: ""
  property var report: null
  property var selected: []
  property bool includeLaunch: false
  property int requestSeq: 0
  property int activeSeq: 0
  property var pendingReq: null

  Connections {
    target: page.host
    function onActiveViewChanged() {
      if (page.host.activeView !== "review") {
        page.requestSeq += 1
        page.pendingReq = null
        if (inspect.running) inspect.running = false
      }
    }
  }

  Layout.fillWidth: true
  Layout.fillHeight: true
  visible: !host.cliMissing && host.activeView === "review"
  spacing: Style.space(10)

  function togglePath(path) {
    var p = String(path || "")
    if (!p) return
    var next = []
    var found = false
    for (var i = 0; i < selected.length; i++) {
      if (selected[i] === p) found = true
      else next.push(selected[i])
    }
    if (!found) next.push(p)
    selected = next
  }

  function reportErr(msg) {
    if (host.reportError) host.reportError(msg)
    else Store.setError(msg)
  }

  function begin(mode, value, name) {
    if (host.cliMissing || host.cliOutdated) return reportErr(catalog.t("service.requireCli"))
    requestSeq += 1
    importing = mode === "import"
    target = value
    displayName = name
    output = ""
    errTail = ""
    report = null
    selected = []
    includeLaunch = false
    scroll.contentY = 0
    host.openView("review")
    forceActiveFocus()
    var cmd = [host.capsuleBin, "--json", importing ? "preview-import" : "inspect-data", target]
    if (inspect.running) {
      pendingReq = { seq: requestSeq, cmd: cmd }
      inspect.running = false
      return
    }
    pendingReq = null
    activeSeq = requestSeq
    inspect.command = cmd
    inspect.inFlight = true
    inspect.running = true
  }

  function formatValue(value) {
    if (typeof value === "boolean") return catalog.t(value ? "review.yes" : "review.no")
    if (Array.isArray(value)) return value.join(", ") || "—"
    if (value && typeof value === "object") {
      var envLines = Store.formatReviewEnvLines(value)
      return envLines.length ? envLines.join(", ") : "—"
    }
    if (value === "" || value === null) return "—"
    var text = String(value)
    return /[\r\n\t\x00-\x1f]/.test(text) ? JSON.stringify(text) : text
  }

  function hasLaunchProfiles() {
    if (!page.report || !page.importing || !Array.isArray(page.report.apps)) return false
    for (var i = 0; i < page.report.apps.length; i++) {
      if (page.report.apps[i].installed && page.report.apps[i].profile) return true
    }
    return false
  }

  function fields(data, labels) {
    var parts = []
    for (var key in labels) {
      if (data[key] !== undefined)
        parts.push(catalog.t(labels[key]) + " = " + formatValue(data[key]))
    }
    return parts.join("   ·   ")
  }

  function describeSettings(data) {
    return fields(data, {
      auto_check_enabled: "settings.autoCheck", check_interval_minutes: "settings.interval",
      watch_folder: "settings.watchFolder", notify_updates: "settings.notify",
      keep_backup: "settings.keepBackup",
      move_on_integrate: "review.move", auto_update_verified: "settings.autoUpdateVerified"
    })
  }

  function describe(entry) {
    if (!entry.installed) return entry.id + " · " + catalog.t("review.skipped")
    var lines = [entry.id]
    var info = fields(entry, {custom_name: "editor.nameSection", hidden: "review.hidden", favorite: "review.favorite"})
    if (info) lines.push(info)
    if (entry.source !== undefined) {
      var src = entry.source
      var source = src ? [src.kind, src.repo, src.url, src.filename_glob, src.tag_prefix].filter(Boolean).join(" · ")
                       : catalog.t("inspector.noSource")
      if (src && src.allow_prereleases) source += " · " + catalog.t("editor.prereleases")
      if (src && src.pinned) source += " · " + catalog.t("row.pinned")
      lines.push(catalog.t("review.source") + " — " + source)
    }
    if (entry.profile) {
      var profFields = fields(entry.profile, {
        autostart: "editor.autostart", autostart_delay: "editor.autostartDelay",
        custom_wrapper: "review.wrapper", custom_wm_class: "editor.wmClass", args: "editor.args",
        sandbox: "editor.sandbox", sandbox_net: "editor.sandboxNet",
        sandbox_strict_dev: "editor.sandboxStrictDev", sandbox_extra_paths: "editor.sandboxPaths",
        portable_home: "editor.portableHome",
        extract_and_run: "editor.extractAndRun", gamemode: "editor.gamemode",
        mangohud: "editor.mangohud", wayland_hint: "review.wayland", hidpi_scale: "review.hidpi"
      })
      if (profFields) lines.push(catalog.t("review.profile") + " — " + profFields)
      if (entry.profile.env !== undefined) {
        var envLines = Store.formatReviewEnvLines(entry.profile.env)
        if (envLines.length > 0) {
          lines.push(catalog.t("review.env") + ":")
          for (var j = 0; j < envLines.length; j++) lines.push("  " + envLines[j])
        } else {
          lines.push(catalog.t("review.env") + " = —")
        }
      }
    }
    return lines.join("\n")
  }

  Process {
    id: inspect
    property bool inFlight: false
    stdout: SplitParser {
      onRead: function(line) { page.output += line + "\n" }
    }
    stderr: SplitParser {
      onRead: function(line) {
        var t = String(line || "").trim()
        if (t) page.errTail = t
      }
    }
    onRunningChanged: {
      if (!running && inFlight) {
        inFlight = false
        page.pendingReq = null
        page.output = ""
        page.errTail = ""
        if (page.host && typeof page.host.handleCliStartFailure === "function") {
          page.host.handleCliStartFailure(page.catalog.t("service.requireCli"))
        } else {
          Store.setCliMissing(true)
          page.reportErr(page.catalog.t("service.requireCli"))
        }
        page.host.openView(page.importing ? "settings" : "library")
      }
    }
    onExited: function(code) {
      inFlight = false
      var env = Store.parseEnvelope(page.output)
      var stderrTail = page.errTail
      var stale = page.activeSeq !== page.requestSeq || page.host.activeView !== "review"
      page.output = ""
      page.errTail = ""
      if (page.pendingReq) {
        var next = page.pendingReq
        page.pendingReq = null
        if (page.host.activeView === "review" && next.seq === page.requestSeq) {
          page.activeSeq = next.seq
          inspect.command = next.cmd
          inspect.inFlight = true
          inspect.running = true
        }
        return
      }
      if (stale) return
      if (code === 0 && env.ok && env.data &&
          (page.importing ? !!env.data.sha256 : env.data.app_id === page.target)) {
        page.report = env.data
      } else {
        page.reportErr(env.error || stderrTail || page.catalog.t("service.failed"))
        page.host.openView(page.importing ? "settings" : "library")
      }
    }
  }

  PanelSectionHeader {
    text: catalog.t(importing ? "review.import" : "review.cleanup")
    foreground: host.fg
  }

  Text {
    Layout.fillWidth: true
    text: page.displayName
    textFormat: Text.PlainText
    elide: Text.ElideMiddle
    color: host.fg
    font.family: host.fontFam
    font.pixelSize: Style.font.body
  }

  Flickable {
    id: scroll
    Layout.fillWidth: true
    Layout.fillHeight: true
    clip: true
    contentWidth: width
    contentHeight: entries.implicitHeight
    boundsBehavior: Flickable.StopAtBounds
    ColumnLayout {
      id: entries
      width: scroll.width
      spacing: Style.space(10)
      Text {
        Layout.fillWidth: true
        text: {
          if (!page.report) return inspect.running ? page.catalog.t("review.loading") : ""
          if (!page.importing) return page.catalog.t(page.report.dirs.length ? "review.dirs" : "review.none")
          return page.report.settings ? page.catalog.t("nav.settings") + " · " + page.describeSettings(page.report.settings) : ""
        }
        visible: text.length > 0
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: host.fgDim
        font.family: host.fontFam
        font.pixelSize: Style.font.bodySmall
      }
      Repeater {
        model: page.report && page.importing ? page.report.apps : []
        Text {
          required property var modelData
          Layout.fillWidth: true
          text: page.describe(modelData)
          textFormat: Text.PlainText
          wrapMode: Text.Wrap
          color: modelData.installed ? page.host.fg : page.host.fgDim
          font.family: page.host.fontFam
          font.pixelSize: Style.font.bodySmall
        }
      }
      Repeater {
        model: page.report && !page.importing ? page.report.dirs : []
        Toggle {
          required property var modelData
          Layout.fillWidth: true
          label: modelData.path
          description: (modelData.kind ? (String(modelData.kind) + " · ") : "") + Store.formatBytes(modelData.size_bytes)
          checked: page.selected.indexOf(modelData.path) >= 0
          foreground: page.host.fg
          accent: page.host.urgentCol
          titleSize: Style.font.bodySmall
          onClicked: page.togglePath(modelData.path)
        }
      }
    }
  }

  Toggle {
    Layout.fillWidth: true
    visible: page.hasLaunchProfiles()
    label: catalog.t("review.launch")
    description: catalog.t("review.warning")
    checked: page.includeLaunch
    onClicked: page.includeLaunch = !page.includeLaunch
  }

  RowLayout {
    Layout.fillWidth: true
    Item { Layout.fillWidth: true }
    Button {
      text: catalog.t("editor.cancel")
      onClicked: host.openView(page.importing ? "settings" : "library")
    }
    Button {
      enabled: !!page.report
      opacity: enabled ? 1.0 : 0.45
      text: page.importing
        ? catalog.t("review.apply")
        : (page.selected.length > 0 ? catalog.t("menu.confirmClean") : catalog.t("menu.confirmRemove"))
      foreground: page.importing ? host.accentCol : host.urgentCol
      accent: page.importing ? host.accentCol : host.urgentCol
      bordered: true
      onClicked: {
        if (!page.report) return
        if (page.importing) {
          var svc = host.service ? host.service() : Store.service()
          if (!svc) {
            console.warn("Capsule: service unavailable for import")
            return page.reportErr(catalog.t("service.requireCli"))
          }
          svc.importLibrary(page.target, page.includeLaunch, page.report.sha256)
        } else {
          var dirs = []
          for (var i = 0; i < page.selected.length; i++) dirs.push(String(page.selected[i]))
          if (host.removeApp) {
            host.removeApp(page.target, page.displayName, true, dirs)
          } else {
            var rsvc = host.service ? host.service() : Store.service()
            if (!rsvc) {
              console.warn("Capsule: service unavailable for remove")
              return page.reportErr(catalog.t("service.requireCli"))
            }
            rsvc.removeApp(page.target, page.displayName, true, dirs)
          }
        }
        page.report = null
        page.selected = []
        host.openView("library")
      }
    }
  }
}
