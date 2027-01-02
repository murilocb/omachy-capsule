import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

ColumnLayout {
  id: catalogPage
  required property var host
  required property var catalog
  property alias searchInput: catalogSearchField
  readonly property int listPageSize: catalogList.pageSize
  Layout.fillWidth: true
  Layout.fillHeight: true
  visible: !host.cliMissing && host.activeView === "catalog"
  spacing: Style.space(10)

  function ensureSelectedVisible() {
    if (catalogList.count > 0) catalogList.positionViewAtIndex(host.catalogSelectedIndex, ListView.Contain)
  }

  function triggerSearch(q, forceRefresh, appendMode) {
    catalogDebounce.stop()
    host.runCatalogSearch(q, forceRefresh, appendMode)
  }

  function triggerSelectedEntry() {
    var arr = host.catalogResults || []
    if (arr.length === 0) return
    var idx = Math.max(0, Math.min(arr.length - 1, host.catalogSelectedIndex))
    var entry = arr[idx]
    if (!entry || !entry.repo) return
    var inst = host.findInstalledCatalogApp(entry.kind, entry.repo)
    if (inst) {
      host.showAppInLibrary(inst)
      return
    }
    var svc = host.service ? host.service() : Store.service()
    if (svc && !host.catalogInstall) {
      svc.installFromCatalog(String(entry.kind || "github") + ":" + String(entry.repo), entry.name || entry.repo)
    }
  }

  Timer {
    id: catalogDebounce
    interval: 250
    repeat: false
    onTriggered: catalogPage.triggerSearch(host.catalogQuery, false, false)
  }

  RowLayout {
    Layout.fillWidth: true
    spacing: Style.space(8)

    ColumnLayout {
      Layout.fillWidth: true
      Layout.minimumWidth: 0
      spacing: Style.space(2)

      Text {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        elide: Text.ElideRight
        text: catalog.t("catalog.title")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.title
        font.weight: Font.DemiBold
        color: host.fg
      }

      Text {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        elide: Text.ElideRight
        text: catalog.t("catalog.subtitle")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.bodySmall
        color: host.fgDim
      }
    }

    Text {
      visible: !host.catalogLoading && host.catalogLoaded
      text: catalog.t("catalog.count").arg(String((host.catalogResults || []).length))
      textFormat: Text.PlainText
      font.family: host.fontFam
      font.pixelSize: Style.font.caption
      color: host.fgDim
    }

    PanelActionButton {
      iconText: "󰑐"
      tooltipText: catalog.t("catalog.refresh")
      foreground: host.catalogLoading ? host.accentCol : host.fg
      hoverColor: host.accentCol
      enabled: !host.catalogLoading
      onClicked: catalogPage.triggerSearch(host.catalogQuery, true, false)
    }
  }

  RowLayout {
    Layout.fillWidth: true
    spacing: Style.space(8)

    TextField {
      id: catalogSearchField
      Layout.fillWidth: true
      Layout.minimumWidth: 0
      placeholderText: catalog.t("integrate.catalogPlaceholder")
      text: host.catalogQuery
      trailingPadding: text.length ? Style.space(32) : 0
      foreground: host.fg
      accent: host.accentCol
      PanelActionButton {
        anchors.right: parent.right
        anchors.rightMargin: Style.space(3)
        anchors.verticalCenter: parent.verticalCenter
        visible: catalogSearchField.text.length > 0
        iconText: "󰅖"
        tooltipText: catalog.t("panel.clearSearch")
        foreground: host.fgDim
        onClicked: {
          host.catalogQuery = ""
          catalogPage.triggerSearch("", false, false)
          catalogSearchField.forceActiveFocus()
        }
      }
      onTextChanged: {
        host.catalogQuery = text
        var trimmed = text.trim()
        if (trimmed.length >= 2 || (trimmed.length === 0 && host.catalogCategory !== "")) {
          catalogDebounce.restart()
        } else {
          catalogDebounce.stop()
          if (trimmed.length === 0 && host.catalogCategory === "") {
            host.runCatalogSearch("", false, false)
          }
        }
      }
      Keys.onDownPressed: {
        var arr = host.catalogResults || []
        if (arr.length > 0) {
          host.catalogSelectedIndex = Math.min(arr.length - 1, host.catalogSelectedIndex + 1)
          catalogPage.ensureSelectedVisible()
        }
      }
      Keys.onUpPressed: {
        var arr = host.catalogResults || []
        if (arr.length > 0) {
          host.catalogSelectedIndex = Math.max(0, host.catalogSelectedIndex - 1)
          catalogPage.ensureSelectedVisible()
        }
      }
      Keys.onPressed: function(ev) {
        if (ev.key !== Qt.Key_PageDown && ev.key !== Qt.Key_PageUp) return
        if (catalogList.count === 0) return
        var delta = ev.key === Qt.Key_PageDown ? catalogList.pageSize : -catalogList.pageSize
        host.catalogSelectedIndex = Math.max(0, Math.min(catalogList.count - 1, host.catalogSelectedIndex + delta))
        catalogPage.ensureSelectedVisible()
        ev.accepted = true
      }
      onAccepted: {
        var trimmed = text.trim()
        if (trimmed !== host.catalogLoadedQuery || host.catalogCategory !== host.catalogLoadedCategory ||
            !host.catalogLoaded || (host.catalogResults || []).length === 0) {
          catalogPage.triggerSearch(text, false, false)
        } else if (!host.catalogLoading) {
          catalogPage.triggerSelectedEntry()
        }
      }
    }

    Button {
      iconText: "󰍉"
      iconSize: Style.font.bodySmall
      text: host.catalogLoading ? catalog.t("integrate.searching") : catalog.t("integrate.searchBtn")
      fontSize: Style.font.bodySmall
      bordered: true
      enabled: !host.catalogLoading
      onClicked: catalogPage.triggerSearch(host.catalogQuery, false, false)
    }
  }

  Flow {
    Layout.fillWidth: true
    spacing: Style.space(4)

    Repeater {
      model: ["", "Utility", "Development", "Game", "AudioVideo", "Office", "Network", "Graphics", "System"]
      delegate: Button {
        required property string modelData
        text: modelData === "Utility" ? catalog.t("catalog.catUtility")
            : modelData === "Development" ? catalog.t("catalog.catDevelopment")
            : modelData === "Game" ? catalog.t("catalog.catGame")
            : modelData === "AudioVideo" ? catalog.t("catalog.catAudioVideo")
            : modelData === "Office" ? catalog.t("catalog.catOffice")
            : modelData === "Network" ? catalog.t("catalog.catNetwork")
            : modelData === "Graphics" ? catalog.t("catalog.catGraphics")
            : modelData === "System" ? catalog.t("catalog.catSystem")
            : catalog.t("catalog.allCategories")
        fontSize: Style.font.caption
        horizontalPadding: Style.space(8)
        verticalPadding: Style.space(3)
        bordered: true
        selected: host.catalogCategory === modelData
        foreground: host.catalogCategory === modelData ? host.accentCol : host.fgDim
        accent: host.accentCol
        onClicked: {
          host.catalogCategory = (host.catalogCategory === modelData && modelData !== "") ? "" : modelData
          catalogPage.triggerSearch(host.catalogQuery, false, false)
        }
      }
    }
  }

  Rectangle {
    Layout.fillWidth: true
    visible: host.catalogInstall !== null
    implicitHeight: catProgCol.implicitHeight + Style.space(14)
    radius: Style.cornerRadius
    color: Util.alpha(host.accentCol, 0.10)
    border.width: 1
    border.color: Util.alpha(host.accentCol, 0.40)

    ColumnLayout {
      id: catProgCol
      anchors.fill: parent
      anchors.margins: Style.space(7)
      spacing: Style.space(4)

      RowLayout {
        Layout.fillWidth: true
        spacing: Style.space(6)
        Text {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          elide: Text.ElideRight
          text: host.catalogInstall
            ? (host.catalogInstall.message || catalog.t("catalog.installing").arg(host.catalogInstall.name || ""))
            : ""
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          font.weight: Font.DemiBold
          color: host.accentCol
        }
        Text {
          visible: host.catalogInstall && (host.catalogInstall.speedBps || 0) > 0
          text: {
            if (!host.catalogInstall) return ""
            var spd = Store.formatSpeed(host.catalogInstall.speedBps)
            var eta = Store.formatEta(host.catalogInstall.etaSeconds)
            return eta ? (spd + " · " + eta) : spd
          }
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        Text {
          text: host.catalogInstall ? (String(host.catalogInstall.percent || 0) + "%") : ""
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.caption
          color: host.fgDim
        }
        PanelActionButton {
          iconText: "󰅖"
          tooltipText: catalog.t("catalog.cancelInstall")
          foreground: host.urgentCol
          onClicked: {
            var svc = host.service ? host.service() : Store.service()
            if (svc) svc.cancelCatalogInstall()
          }
        }
      }

      Rectangle {
        Layout.fillWidth: true
        height: Style.space(4)
        radius: height / 2
        color: Util.alpha(host.fg, 0.12)

        Rectangle {
          height: parent.height
          radius: parent.radius
          color: host.accentCol
          width: parent.width * Math.max(0.04, Math.min(1.0, (host.catalogInstall ? (host.catalogInstall.percent || 0) : 0) / 100.0))
          Behavior on width {
            NumberAnimation {
              duration: Style.duration(140)
              easing.type: Easing.OutCubic
            }
          }
        }
      }
    }
  }

  Item {
    id: catalogListWrap
    Layout.fillWidth: true
    Layout.fillHeight: true

    readonly property bool hasOverflow: catalogList.contentHeight > catalogList.height + 2

    ColumnLayout {
      anchors.centerIn: parent
      width: Math.min(parent.width - Style.space(32), Style.space(480))
      visible: !host.catalogLoading && !host.catalogLoaded && host.catalogQuery.trim() === "" && host.catalogCategory === ""
      spacing: Style.space(10)

      Text {
        Layout.alignment: Qt.AlignHCenter
        text: "󰖟"
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.icon * 1.9
        color: host.accentCol
      }

      Text {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignHCenter
        text: catalog.t("catalog.promptTitle")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.title
        font.weight: Font.Medium
        color: host.fg
      }

      Text {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        text: catalog.t("catalog.promptHint")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.bodySmall
        color: host.fgDim
      }

      Flow {
        Layout.alignment: Qt.AlignHCenter
        Layout.maximumWidth: parent.width
        spacing: Style.space(6)
        Repeater {
          model: ["Obsidian", "KeePassXC", "Bitwarden", "Joplin", "Audacity", "Heroic"]
          delegate: Button {
            required property string modelData
            text: modelData
            fontSize: Style.font.caption
            horizontalPadding: Style.space(9)
            verticalPadding: Style.space(4)
            bordered: true
            accent: host.accentCol
            onClicked: {
              host.catalogQuery = modelData
              catalogPage.triggerSearch(modelData, false, false)
            }
          }
        }
      }
    }

    ColumnLayout {
      anchors.centerIn: parent
      visible: host.catalogLoading && (!host.catalogResults || host.catalogResults.length === 0)
      spacing: Style.space(8)
      Text {
        Layout.alignment: Qt.AlignHCenter
        text: catalog.t("catalog.loading")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.bodySmall
        color: host.fgDim
      }
    }

    ColumnLayout {
      anchors.centerIn: parent
      visible: !host.catalogLoading && host.catalogLoaded && (!host.catalogResults || host.catalogResults.length === 0)
      spacing: Style.space(10)
      Text {
        Layout.alignment: Qt.AlignHCenter
        text: catalog.t("catalog.empty")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.bodySmall
        color: host.fgDim
      }
      Button {
        Layout.alignment: Qt.AlignHCenter
        visible: host.catalogQuery !== "" || host.catalogCategory !== ""
        text: catalog.t("panel.resetFilters")
        bordered: true
        onClicked: {
          host.catalogQuery = ""
          host.catalogCategory = ""
          catalogPage.triggerSearch("", false, false)
          catalogSearchField.forceActiveFocus()
        }
      }
    }

    ListView {
      id: catalogList
      anchors.fill: parent
      visible: host.catalogResults && host.catalogResults.length > 0
      clip: true
      boundsBehavior: Flickable.StopAtBounds
      spacing: Style.space(6)
      reuseItems: true
      cacheBuffer: Style.space(120)
      model: host.catalogResults || []
      readonly property int pageSize: Math.max(1, Math.floor(height * count / Math.max(1, contentHeight)))
      readonly property real scrollOffset: contentY - originY

      footer: Item {
        width: catalogList.width - (catalogListWrap.hasOverflow ? Style.space(8) : 0)
        height: host.catalogHasMore ? (loadMoreBtn.implicitHeight + Style.space(14)) : 0
        visible: host.catalogHasMore

        Button {
          id: loadMoreBtn
          anchors.centerIn: parent
          iconText: "󰅀"
          iconSize: Style.font.caption
          text: host.catalogLoading ? catalog.t("catalog.loadingMore") : catalog.t("catalog.loadMore")
          fontSize: Style.font.caption
          horizontalPadding: Style.space(14)
          verticalPadding: Style.space(5)
          bordered: true
          enabled: !host.catalogLoading
          onClicked: catalogPage.triggerSearch(host.catalogLoadedQuery, false, true)
        }
      }

      delegate: CursorSurface {
        id: catCard
        required property var modelData
        required property int index
        readonly property bool isSelected: host.catalogSelectedIndex === index
        readonly property var installedApp: host.findInstalledCatalogApp(modelData.kind, modelData.repo)
        readonly property bool alreadyInstalled: installedApp !== null
        readonly property string installSpec: String(modelData.kind || "github") + ":" + String(modelData.repo || "")
        readonly property bool installingThis: !!host.catalogInstall && host.catalogInstall.spec === installSpec
        readonly property string resolvedIconPath: {
          if (installedApp && installedApp.icon_path) return String(installedApp.icon_path)
          if (modelData && modelData.icon_path) return String(modelData.icon_path)
          if (modelData && modelData.icon_rel && host.catalogIconMap && host.catalogIconMap[modelData.icon_rel]) {
            return String(host.catalogIconMap[modelData.icon_rel])
          }
          return ""
        }
        readonly property string projectUrl: {
          var hp = String(modelData.homepage || "").trim()
          if (/^https:\/\//i.test(hp)) return hp
          return Store.releasePageUrl({ kind: modelData.kind || "github", repo: modelData.repo || "" })
        }

        width: catalogList.width - (catalogListWrap.hasOverflow ? Style.space(8) : 0)
        implicitHeight: catRow.implicitHeight + Style.space(14)
        hasCursor: catMouse.containsMouse
        current: isSelected
        bordered: true
        foreground: host.fg
        accent: host.accentCol

        MouseArea {
          id: catMouse
          anchors.fill: parent
          hoverEnabled: true
          cursorShape: Qt.PointingHandCursor
          onClicked: host.catalogSelectedIndex = catCard.index
        }

        RowLayout {
          id: catRow
          anchors.fill: parent
          anchors.margins: Style.space(8)
          spacing: Style.space(9)

          Rectangle {
            Layout.preferredWidth: Style.space(34)
            Layout.preferredHeight: Style.space(34)
            Layout.alignment: Qt.AlignVCenter
            radius: Style.cornerRadius
            color: Util.alpha(host.fg, 0.08)
            border.width: 1
            border.color: Util.alpha(host.fg, 0.10)

            Image {
              id: catIcon
              anchors.fill: parent
              anchors.margins: Style.space(3)
              visible: catCard.resolvedIconPath !== "" && status === Image.Ready
              source: catCard.resolvedIconPath ? ("file://" + catCard.resolvedIconPath) : ""
              fillMode: Image.PreserveAspectFit
              asynchronous: true
              smooth: true
              cache: true
              sourceSize.width: 64
              sourceSize.height: 64
            }

            Text {
              anchors.centerIn: parent
              visible: !catIcon.visible
              text: "\uf487"
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.icon * 1.05
              color: host.fgDim
            }
          }

          ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            spacing: Style.space(3)

            RowLayout {
              Layout.fillWidth: true
              spacing: Style.space(6)

              Text {
                Layout.maximumWidth: parent.width * 0.48
                elide: Text.ElideRight
                text: modelData.name || ""
                textFormat: Text.PlainText
                font.family: host.fontFam
                font.pixelSize: Style.font.body
                font.weight: Font.DemiBold
                color: host.fg
              }

              Rectangle {
                visible: catCard.alreadyInstalled
                radius: Style.cornerRadius
                color: Util.alpha(host.okCol, 0.16)
                border.width: 1
                border.color: Util.alpha(host.okCol, 0.45)
                implicitWidth: instLbl.implicitWidth + Style.space(8)
                implicitHeight: instLbl.implicitHeight + Style.space(2)
                Text {
                  id: instLbl
                  anchors.centerIn: parent
                  text: catalog.t("catalog.installed")
                  textFormat: Text.PlainText
                  font.family: host.fontFam
                  font.pixelSize: Style.font.caption
                  color: host.okCol
                }
              }

              Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                elide: Text.ElideRight
                text: {
                  var parts = []
                  if (modelData.repo) parts.push(String(modelData.repo))
                  if (Array.isArray(modelData.categories) && modelData.categories.length > 0) {
                    parts.push(String(modelData.categories[0]))
                  }
                  return parts.join(" · ")
                }
                textFormat: Text.PlainText
                font.family: host.fontFam
                font.pixelSize: Style.font.caption
                color: host.fgFaint
              }
            }

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              visible: !!modelData.description
              wrapMode: Text.WordWrap
              maximumLineCount: 2
              elide: Text.ElideRight
              text: modelData.description || ""
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              color: host.fgDim
            }
          }

          PanelActionButton {
            visible: catCard.projectUrl !== ""
            iconText: "󰌹"
            tooltipText: catalog.t("catalog.openHome")
            foreground: host.fgDim
            hoverColor: host.accentCol
            onClicked: {
              var svc = host.service ? host.service() : Store.service()
              if (svc) svc.openUrl(catCard.projectUrl)
              host.dismissIfUnpinned()
            }
          }

          PanelActionButton {
            visible: !catCard.alreadyInstalled
            iconText: "󰍉"
            tooltipText: catalog.t("catalog.inspect")
            foreground: host.fgDim
            hoverColor: host.accentCol
            onClicked: host.selectCatalogEntry(modelData)
          }

          Button {
            visible: catCard.alreadyInstalled
            iconText: "󰀻"
            iconSize: Style.font.caption
            text: catalog.t("catalog.showInLibrary")
            fontSize: Style.font.caption
            horizontalPadding: Style.space(9)
            verticalPadding: Style.space(4)
            bordered: true
            accent: host.accentCol
            foreground: host.fg
            onClicked: host.showAppInLibrary(catCard.installedApp)
          }

          Button {
            visible: !catCard.alreadyInstalled
            iconText: "󰇚"
            iconSize: Style.font.caption
            text: catCard.installingThis
              ? (String((host.catalogInstall && host.catalogInstall.percent) || 0) + "%")
              : catalog.t("catalog.install")
            fontSize: Style.font.caption
            horizontalPadding: Style.space(9)
            verticalPadding: Style.space(4)
            bordered: true
            selected: !catCard.installingThis
            enabled: !host.catalogInstall
            accent: host.accentCol
            foreground: host.accentCol
            onClicked: {
              host.catalogSelectedIndex = catCard.index
              var svc = host.service ? host.service() : Store.service()
              if (svc) svc.installFromCatalog(catCard.installSpec, modelData.name || modelData.repo)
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
      visible: catalogListWrap.hasOverflow && catalogList.scrollOffset > 2
    }

    EdgeMist {
      anchors.bottom: parent.bottom
      anchors.left: parent.left
      anchors.right: parent.right
      height: Style.space(22)
      edge: "bottom"
      tint: Commons.Color.popups.background
      visible: catalogListWrap.hasOverflow && (catalogList.scrollOffset + catalogList.height) < (catalogList.contentHeight - 2)
    }

    Rectangle {
      visible: catalogListWrap.hasOverflow
      anchors.top: parent.top
      anchors.bottom: parent.bottom
      anchors.right: parent.right
      anchors.topMargin: Style.space(2)
      anchors.bottomMargin: Style.space(2)
      width: Style.space(3)
      radius: width / 2
      color: Util.alpha(host.fg, 0.08)

      Rectangle {
        width: parent.width
        radius: width / 2
        color: Util.alpha(host.accentCol, 0.55)
        y: catalogList.contentHeight > 0
          ? Math.max(0, Math.min(parent.height - height, (catalogList.scrollOffset / catalogList.contentHeight) * parent.height))
          : 0
        height: catalogList.contentHeight > 0
          ? Math.max(Style.space(24), (catalogList.height / catalogList.contentHeight) * parent.height)
          : parent.height
      }
    }
  }
}
