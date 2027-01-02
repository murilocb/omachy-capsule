import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

ColumnLayout {
  id: editorRoot
  required property var host
  required property var catalog
  property bool showAdvanced: false
  width: parent.width
  visible: host.inspectorTab === "config"
  spacing: Style.space(8)

  readonly property bool hasSandboxConflict: host.editSandbox && (host.editPortableHome || host.editWrapper.trim().length > 0)

  Connections {
    target: editorRoot.host
    function onSelectedAppIdChanged() { editorRoot.showAdvanced = false }
    function onEditorConflictRevealChanged() { editorRoot.showAdvanced = true }
  }

  PanelSectionHeader {
    text: catalog.t("editor.nameSection")
    foreground: host.fg
  }

  TextField {
    Layout.fillWidth: true
    Layout.minimumWidth: 0
    placeholderText: catalog.t("editor.displayName")
    text: host.editDisplayName
    foreground: host.fg
    accent: host.accentCol
    onTextChanged: host.editDisplayName = text
  }

  PanelSectionHeader {
    text: catalog.t("editor.sourceSection")
    foreground: host.fg
  }

  Flow {
    Layout.fillWidth: true
    spacing: Style.space(4)
    Repeater {
      model: ["github", "gitlab", "codeberg", "forgejo", "zsync", "electron-yml", "static"]
      delegate: Button {
        required property string modelData
        text: modelData
        fontSize: Style.font.caption
        horizontalPadding: Style.space(8)
        verticalPadding: Style.space(4)
        selected: host.editKind === modelData
        bordered: true
        accent: host.accentCol
        onClicked: host.editKind = modelData
      }
    }
  }

  TextField {
    Layout.fillWidth: true
    Layout.minimumWidth: 0
    visible: host.editKind === "github" || host.editKind === "gitlab" || host.editKind === "codeberg" || host.editKind === "forgejo"
    placeholderText: catalog.t("editor.repo")
    text: host.editRepo
    foreground: host.fg
    accent: host.accentCol
    onTextChanged: host.editRepo = text
  }

  TextField {
    Layout.fillWidth: true
    Layout.minimumWidth: 0
    visible: host.editKind === "zsync" || host.editKind === "static" || host.editKind === "electron-yml" || host.editKind === "gitlab" || host.editKind === "forgejo"
    placeholderText: catalog.t("editor.url")
    text: host.editUrl
    foreground: host.fg
    accent: host.accentCol
    onTextChanged: host.editUrl = text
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
        text: catalog.t("editor.pinned")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.caption
        color: host.fgDim
      }
      ToggleSwitch {
        checked: host.editPinned
        onToggled: host.editPinned = !host.editPinned
      }
    }

    RowLayout {
      Layout.fillWidth: true
      Text {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        elide: Text.ElideRight
        text: catalog.t("editor.prereleases")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.caption
        color: host.fgDim
      }
      ToggleSwitch {
        checked: host.editPrereleases
        onToggled: host.editPrereleases = !host.editPrereleases
      }
    }

    RowLayout {
      Layout.fillWidth: true
      Text {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        elide: Text.ElideRight
        text: catalog.t("editor.allowUnverified")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.caption
        color: host.fgDim
      }
      ToggleSwitch {
        checked: host.editAllowUnverified
        onToggled: host.editAllowUnverified = !host.editAllowUnverified
      }
    }
  }

  PanelSectionHeader {
    text: catalog.t("editor.launchSection")
    foreground: host.fg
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
        text: catalog.t("editor.sandbox")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.caption
        color: host.fgDim
      }
      ToggleSwitch {
        checked: host.editSandbox
        onToggled: host.editSandbox = !host.editSandbox
      }
    }

    RowLayout {
      Layout.fillWidth: true
      Text {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        elide: Text.ElideRight
        text: catalog.t("editor.autostart")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.caption
        color: host.fgDim
      }
      ToggleSwitch {
        checked: host.editAutostart
        onToggled: host.editAutostart = !host.editAutostart
      }
    }
  }

  Rectangle {
    Layout.fillWidth: true
    visible: editorRoot.hasSandboxConflict
    implicitHeight: conflictRow.implicitHeight + Style.space(10)
    radius: Style.cornerRadius
    color: Util.alpha(host.warningCol, 0.14)
    border.width: 1
    border.color: Util.alpha(host.warningCol, 0.45)

    RowLayout {
      id: conflictRow
      anchors.fill: parent
      anchors.margins: Style.space(6)
      spacing: Style.space(6)

      Text {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        wrapMode: Text.WordWrap
        text: "󰀪 " + catalog.t(host.editPortableHome ? "editor.portableConflict" : "editor.conflict")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.caption
        color: host.warningCol
      }

      Button {
        visible: !editorRoot.showAdvanced
        text: catalog.t("editor.advancedShow")
        fontSize: Style.font.caption
        horizontalPadding: Style.space(7)
        verticalPadding: Style.space(2)
        bordered: true
        accent: host.warningCol
        foreground: host.warningCol
        onClicked: editorRoot.showAdvanced = true
      }
    }
  }

  Button {
    Layout.fillWidth: true
    leftAlign: true
    iconText: editorRoot.showAdvanced ? "󰅀" : "󰅂"
    iconSize: Style.font.caption
    text: catalog.t("editor.advancedShow")
    fontSize: Style.font.caption
    horizontalPadding: Style.space(8)
    verticalPadding: Style.space(4)
    bordered: true
    foreground: editorRoot.showAdvanced ? host.accentCol : host.fgDim
    accent: host.accentCol
    onClicked: editorRoot.showAdvanced = !editorRoot.showAdvanced
  }

  ColumnLayout {
    Layout.fillWidth: true
    visible: editorRoot.showAdvanced
    spacing: Style.space(8)

    RowLayout {
      Layout.fillWidth: true
      spacing: Style.space(6)
      TextField {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        placeholderText: catalog.t("editor.glob")
        text: host.editGlob
        foreground: host.fg
        accent: host.accentCol
        onTextChanged: host.editGlob = text
      }
      TextField {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        placeholderText: catalog.t("editor.tagPrefix")
        text: host.editTagPrefix
        foreground: host.fg
        accent: host.accentCol
        onTextChanged: host.editTagPrefix = text
      }
    }

    TextField {
      Layout.fillWidth: true
      Layout.minimumWidth: 0
      placeholderText: catalog.t("editor.args")
      text: host.editArgs
      foreground: host.fg
      accent: host.accentCol
      onTextChanged: host.editArgs = text
    }

    TextField {
      Layout.fillWidth: true
      Layout.minimumWidth: 0
      placeholderText: catalog.t("editor.env")
      text: host.editEnvText
      foreground: host.fg
      accent: host.accentCol
      onTextChanged: host.editEnvText = text
    }

    TextField {
      Layout.fillWidth: true
      Layout.minimumWidth: 0
      placeholderText: catalog.t("editor.wrapper")
      text: host.editWrapper
      foreground: host.fg
      accent: host.accentCol
      onTextChanged: host.editWrapper = text
    }

    RowLayout {
      Layout.fillWidth: true
      spacing: Style.space(6)
      ColumnLayout {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        spacing: Style.space(2)
        Text {
          text: catalog.t("editor.wmClass")
          textFormat: Text.PlainText
          elide: Text.ElideRight
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        TextField {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          placeholderText: catalog.t("editor.wmClass")
          text: host.editWmClass
          foreground: host.fg
          accent: host.accentCol
          onTextChanged: host.editWmClass = text
        }
      }
      ColumnLayout {
        Layout.preferredWidth: Style.space(125)
        Layout.minimumWidth: Style.space(96)
        spacing: Style.space(2)
        Text {
          text: catalog.t("editor.autostartDelay")
          textFormat: Text.PlainText
          elide: Text.ElideRight
          Layout.fillWidth: true
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        TextField {
          Layout.fillWidth: true
          placeholderText: catalog.t("editor.autostartDelay")
          text: host.editAutostartDelay
          foreground: host.fg
          accent: host.accentCol
          onTextChanged: host.editAutostartDelay = text
        }
      }
    }

    RowLayout {
      Layout.fillWidth: true
      spacing: Style.space(6)
      ColumnLayout {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        spacing: Style.space(2)
        Text {
          text: catalog.t("editor.hidpi")
          textFormat: Text.PlainText
          elide: Text.ElideRight
          Layout.fillWidth: true
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        TextField {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          placeholderText: catalog.t("editor.hidpi")
          text: host.editHidpi
          foreground: host.fg
          accent: host.accentCol
          onTextChanged: host.editHidpi = text
        }
      }
      ColumnLayout {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        spacing: Style.space(2)
        Text {
          text: catalog.t("editor.wayland")
          textFormat: Text.PlainText
          elide: Text.ElideRight
          Layout.fillWidth: true
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        TextField {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          placeholderText: catalog.t("editor.wayland")
          text: host.editWayland
          foreground: host.fg
          accent: host.accentCol
          onTextChanged: host.editWayland = text
        }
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
          text: catalog.t("editor.gamemode")
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        ToggleSwitch {
          checked: host.editGamemode
          onToggled: host.editGamemode = !host.editGamemode
        }
      }

      RowLayout {
        Layout.fillWidth: true
        Text {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          elide: Text.ElideRight
          text: catalog.t("editor.mangohud")
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        ToggleSwitch {
          checked: host.editMangohud
          onToggled: host.editMangohud = !host.editMangohud
        }
      }

      RowLayout {
        Layout.fillWidth: true
        Text {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          elide: Text.ElideRight
          text: catalog.t("editor.extractAndRun")
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        ToggleSwitch {
          checked: host.editExtractAndRun
          onToggled: host.editExtractAndRun = !host.editExtractAndRun
        }
      }

      RowLayout {
        Layout.fillWidth: true
        Text {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          elide: Text.ElideRight
          text: catalog.t("editor.portableHome")
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        ToggleSwitch {
          checked: host.editPortableHome
          onToggled: host.editPortableHome = !host.editPortableHome
        }
      }
    }

    ColumnLayout {
      Layout.fillWidth: true
      visible: host.editSandbox
      spacing: Style.space(6)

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
            text: catalog.t("editor.sandboxNet")
            textFormat: Text.PlainText
            font.family: host.fontFam
            font.pixelSize: Style.font.caption
            color: host.fgDim
          }
          ToggleSwitch {
            checked: host.editSandboxNet
            onToggled: host.editSandboxNet = !host.editSandboxNet
          }
        }

        RowLayout {
          Layout.fillWidth: true
          Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            elide: Text.ElideRight
            text: catalog.t("editor.sandboxStrictDev")
            textFormat: Text.PlainText
            font.family: host.fontFam
            font.pixelSize: Style.font.caption
            color: host.fgDim
          }
          ToggleSwitch {
            checked: host.editSandboxStrictDev
            onToggled: host.editSandboxStrictDev = !host.editSandboxStrictDev
          }
        }
      }

      TextField {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        placeholderText: catalog.t("editor.sandboxPaths")
        text: host.editSandboxPaths
        foreground: host.fg
        accent: host.accentCol
        onTextChanged: host.editSandboxPaths = text
      }
    }

    ColumnLayout {
      Layout.fillWidth: true
      visible: host.selectedApp && host.selectedApp.update_source &&
               (host.selectedApp.update_source.kind === "github" ||
                host.selectedApp.update_source.kind === "gitlab" ||
                host.selectedApp.update_source.kind === "codeberg" ||
                host.selectedApp.update_source.kind === "forgejo")
      spacing: Style.space(6)

      RowLayout {
        Layout.fillWidth: true
        PanelSectionHeader {
          Layout.fillWidth: true
          text: catalog.t("editor.versionsSection")
          foreground: host.fg
        }
        Button {
          readonly property bool loadingHere: host.versionsLoading && !!host.selectedApp && host.versionsAppId === host.selectedApp.id
          iconText: "󰋚"
          iconSize: Style.font.caption
          text: loadingHere ? catalog.t("editor.loadingVersions") : catalog.t("editor.loadVersions")
          fontSize: Style.font.caption
          enabled: !loadingHere
          bordered: true
          onClicked: {
            if (host.selectedApp) host.loadVersions(host.selectedApp.id)
          }
        }
      }

      ColumnLayout {
        Layout.fillWidth: true
        visible: host.selectedApp && host.versionsAppId === host.selectedApp.id && host.versionsList.length > 0
        spacing: Style.space(4)

        Repeater {
          model: (host.selectedApp && host.versionsAppId === host.selectedApp.id) ? host.versionsList : []
          delegate: Rectangle {
            required property var modelData
            Layout.fillWidth: true
            implicitHeight: verRow.implicitHeight + Style.space(10)
            radius: Style.cornerRadius
            color: host.subtleFill
            border.width: 1
            border.color: host.borderHairline

            RowLayout {
              id: verRow
              anchors.fill: parent
              anchors.margins: Style.space(5)
              spacing: Style.space(6)

              ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: Style.space(1)

                Text {
                  Layout.fillWidth: true
                  Layout.minimumWidth: 0
                  elide: Text.ElideRight
                  text: String(modelData.tag || "") + (modelData.prerelease ? " [pre]" : "")
                  textFormat: Text.PlainText
                  font.family: host.fontFam
                  font.pixelSize: Style.font.caption
                  font.weight: Font.DemiBold
                  color: host.fg
                }

                Text {
                  Layout.fillWidth: true
                  Layout.minimumWidth: 0
                  elide: Text.ElideRight
                  text: {
                    var parts = []
                    if (modelData.published_at) parts.push(String(modelData.published_at).slice(0, 10))
                    if (modelData.verification) parts.push(String(modelData.verification))
                    if (modelData.asset_name) parts.push(String(modelData.asset_name))
                    return parts.join(" · ")
                  }
                  textFormat: Text.PlainText
                  font.family: host.fontFam
                  font.pixelSize: Style.font.caption
                  color: host.fgDim
                }
              }

              Button {
                readonly property bool isCurrent: {
                  if (!host.selectedApp) return false
                  var pfx = (host.selectedApp.update_source && host.selectedApp.update_source.tag_prefix)
                    ? String(host.selectedApp.update_source.tag_prefix)
                    : ""
                  if (typeof Store.normalizeVersionTag === "function") {
                    return Store.normalizeVersionTag(host.selectedApp.version, pfx) ===
                      Store.normalizeVersionTag(modelData.tag, pfx)
                  }
                  return String(host.selectedApp.version || "").replace(/^v/i, "") ===
                    String(modelData.tag || "").replace(/^v/i, "")
                }
                text: isCurrent ? catalog.t("editor.currentVersion") : catalog.t("editor.installVersion")
                fontSize: Style.font.caption
                horizontalPadding: Style.space(8)
                verticalPadding: Style.space(3)
                enabled: !isCurrent && !host.selectedJob
                bordered: true
                accent: host.accentCol
                onClicked: {
                  var svc = host.service ? host.service() : Store.service()
                  if (svc && host.selectedApp && modelData.tag) {
                    svc.queueUpdate(host.selectedApp.id, host.editAllowUnverified, String(modelData.tag))
                    host.inspectorTab = "overview"
                  }
                }
              }
            }
          }
        }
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
      text: catalog.t("editor.chooseIcon")
      fontSize: Style.font.caption
      bordered: true
      onClicked: {
        if (host.selectedApp) host.startFilePick("icon", host.selectedApp.id, host.selectedApp.name)
      }
    }

    Button {
      iconText: "󰑐"
      iconSize: Style.font.caption
      text: catalog.t("editor.resetIcon")
      fontSize: Style.font.caption
      bordered: true
      onClicked: {
        var svc = host.service ? host.service() : Store.service()
        if (svc && host.selectedApp) svc.resetIcon(host.selectedApp.id, host.selectedApp.name)
      }
    }

    Button {
      iconText: "󰍉"
      iconSize: Style.font.caption
      text: catalog.t("editor.detectSource")
      fontSize: Style.font.caption
      bordered: true
      onClicked: {
        var svc = host.service ? host.service() : Store.service()
        if (svc && host.selectedApp) svc.detectSource(host.selectedApp.id, host.selectedApp.name)
        host.inspectorTab = "overview"
      }
    }

    Button {
      visible: host.selectedApp && !!host.selectedApp.update_source
      text: catalog.t("editor.clearSource")
      fontSize: Style.font.caption
      foreground: host.urgentCol
      bordered: true
      onClicked: {
        var svc = host.service ? host.service() : Store.service()
        if (svc && host.selectedApp) svc.saveSource(host.selectedApp.id, host.selectedApp.name, { clear: true })
        host.inspectorTab = "overview"
      }
    }

    Button {
      iconText: "󰄬"
      iconSize: Style.font.caption
      text: catalog.t("editor.save")
      fontSize: Style.font.caption
      bordered: true
      selected: true
      accent: host.accentCol
      foreground: host.accentCol
      onClicked: host.saveEditor(host.selectedApp)
    }
  }
}
