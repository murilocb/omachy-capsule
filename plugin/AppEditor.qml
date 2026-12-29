import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

ColumnLayout {
  required property var host
  required property var catalog
  width: parent.width
  visible: host.inspectorTab === "config"
  spacing: Style.space(8)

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
      model: ["github", "gitlab", "codeberg", "zsync", "electron-yml", "static"]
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
  }

  PanelSectionHeader {
    text: catalog.t("editor.launchSection")
    foreground: host.fg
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
    TextField {
      Layout.fillWidth: true
      Layout.minimumWidth: 0
      placeholderText: catalog.t("editor.wmClass")
      text: host.editWmClass
      foreground: host.fg
      accent: host.accentCol
      onTextChanged: host.editWmClass = text
    }
    TextField {
      Layout.preferredWidth: Style.space(110)
      Layout.minimumWidth: Style.space(84)
      placeholderText: catalog.t("editor.autostartDelay")
      text: host.editAutostartDelay
      foreground: host.fg
      accent: host.accentCol
      onTextChanged: host.editAutostartDelay = text
    }
  }

  RowLayout {
    Layout.fillWidth: true
    spacing: Style.space(6)
    TextField {
      Layout.fillWidth: true
      Layout.minimumWidth: 0
      placeholderText: catalog.t("editor.hidpi")
      text: host.editHidpi
      foreground: host.fg
      accent: host.accentCol
      onTextChanged: host.editHidpi = text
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
