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
  Layout.fillWidth: true
  Layout.fillHeight: true
  visible: !host.cliMissing && host.activeView === "catalog"
  spacing: Style.space(10)

  Timer {
    id: catalogDebounce
    interval: 250
    repeat: false
    onTriggered: host.runCatalogSearch(host.catalogQuery, false)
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
      onClicked: host.runCatalogSearch(host.catalogQuery, true)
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
          catalogDebounce.stop()
          host.runCatalogSearch("", false)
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
            host.catalogResults = []
            host.catalogLoaded = false
          }
        }
      }
      onAccepted: {
        catalogDebounce.stop()
        host.runCatalogSearch(text, false)
      }
    }

    Button {
      iconText: "󰍉"
      iconSize: Style.font.bodySmall
      text: host.catalogLoading ? catalog.t("integrate.searching") : catalog.t("integrate.searchBtn")
      fontSize: Style.font.bodySmall
      bordered: true
      enabled: !host.catalogLoading
      onClicked: {
        catalogDebounce.stop()
        host.runCatalogSearch(host.catalogQuery, false)
      }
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
          catalogDebounce.stop()
          host.runCatalogSearch(host.catalogQuery, false)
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
          model: ["Obsidian", "Blender", "Krita", "FreeCAD", "Godot", "Audacity"]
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
              host.runCatalogSearch(modelData, false)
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
          host.runCatalogSearch("", false)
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
      model: host.catalogResults || []
      readonly property real scrollOffset: contentY - originY

      delegate: Rectangle {
        id: catCard
        required property var modelData
        readonly property bool alreadyInstalled: host.isCatalogRepoInstalled(modelData.kind, modelData.repo)
        readonly property string projectUrl: {
          var hp = String(modelData.homepage || "").trim()
          if (/^https:\/\//i.test(hp)) return hp
          return Store.releasePageUrl({ kind: modelData.kind || "github", repo: modelData.repo || "" })
        }

        width: catalogList.width - (catalogListWrap.hasOverflow ? Style.space(8) : 0)
        implicitHeight: catRow.implicitHeight + Style.space(14)
        radius: Style.cornerRadius
        color: host.subtleFill
        border.width: 1
        border.color: host.borderHairline

        RowLayout {
          id: catRow
          anchors.fill: parent
          anchors.margins: Style.space(8)
          spacing: Style.space(10)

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

          Button {
            iconText: "󰐕"
            iconSize: Style.font.caption
            text: catalog.t("catalog.inspect")
            fontSize: Style.font.caption
            horizontalPadding: Style.space(9)
            verticalPadding: Style.space(4)
            bordered: true
            accent: host.accentCol
            foreground: host.accentCol
            onClicked: host.selectCatalogEntry(modelData)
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
