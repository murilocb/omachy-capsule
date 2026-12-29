import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

Flickable {
  required property var host
  required property var catalog
  property alias sourceInput: addInputField
  Layout.fillWidth: true
  Layout.fillHeight: true
  visible: !host.cliMissing && host.activeView === "add"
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
        text: catalog.t("integrate.title")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.title
        font.weight: Font.DemiBold
        color: host.fg
      }

      Text {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        wrapMode: Text.WordWrap
        text: catalog.t("integrate.subtitle")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.bodySmall
        color: host.fgDim
      }
    }

    RowLayout {
      Layout.fillWidth: true
      spacing: Style.space(8)

      TextField {
        id: addInputField
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        placeholderText: catalog.t("integrate.placeholder")
        text: host.addSourceInput
        foreground: host.fg
        accent: host.accentCol
        onTextChanged: host.addSourceInput = text
        onAccepted: host.runPreview(text)
      }

      Button {
        iconText: "󰉋"
        iconSize: Style.font.bodySmall
        text: catalog.t("integrate.browse")
        fontSize: Style.font.bodySmall
        bordered: true
        onClicked: host.startFilePick("add", "", "")
      }

      Button {
        iconText: "󰍉"
        iconSize: Style.font.bodySmall
        text: catalog.t("integrate.preview")
        fontSize: Style.font.bodySmall
        bordered: true
        enabled: host.canPreviewInput(host.addSourceInput) && !host.previewLoading
        onClicked: host.runPreview(host.addSourceInput)
      }
    }

    // Preview card (when inspected)
    Rectangle {
      Layout.fillWidth: true
      visible: host.previewData !== null
      implicitHeight: previewCardCol.implicitHeight + Style.space(18)
      radius: Style.cornerRadius
      color: Util.alpha(host.accentCol, 0.10)
      border.width: 1
      border.color: Util.alpha(host.accentCol, 0.40)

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
            if (!host.previewData) return ""
            if (host.previewData.is_repo) {
              return catalog.t("integrate.repoSummary")
                .arg(host.previewData.version || "latest")
                .arg(host.previewData.asset_name || "")
                .arg(host.previewData.verification || "none")
            }
            return (host.previewData.name || "") + "  ·  " + catalog.t("integrate.format")
              .arg(host.previewData.format || "unknown")
              .arg(host.previewData.arch || "x86_64")
          }
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.body
          font.weight: Font.DemiBold
          color: host.accentCol
        }

        Text {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          visible: host.previewData && !!host.previewData.suggested_source
          elide: Text.ElideRight
          text: host.previewData && host.previewData.suggested_source
            ? catalog.t("integrate.suggestedSource")
                .arg(host.previewData.suggested_source.kind || "")
                .arg(host.previewData.suggested_source.repo || host.previewData.suggested_source.url || "")
            : ""
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.bodySmall
          color: host.okCol
        }

        Text {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          visible: host.previewData && !!host.previewData.synthetic_fallback
          wrapMode: Text.WordWrap
          text: catalog.t("integrate.syntheticNotice")
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.bodySmall
          color: host.fgDim
        }

        RowLayout {
          Layout.fillWidth: true
          visible: host.previewData && !host.previewData.is_repo && !!host.previewData.file_path
          spacing: Style.space(6)
          Button {
            iconText: "󰐊"
            iconSize: Style.font.caption
            text: catalog.t("integrate.tryOnce")
            fontSize: Style.font.caption
            bordered: true
            onClicked: {
              var svc = host.service ? host.service() : Store.service()
              if (svc && host.previewData && host.previewData.file_path) {
                svc.tryRunApp(host.previewData.file_path, true)
                host.dismissIfUnpinned()
              }
            }
          }
          Item { Layout.fillWidth: true }
        }
      }
    }

    PanelSeparator { Layout.fillWidth: true }

    PanelSectionHeader {
      text: catalog.t("integrate.catalogSection")
      foreground: host.fg
    }

    Timer {
      id: catalogDebounce
      interval: 250
      repeat: false
      onTriggered: {
        if (host.catalogQuery.trim().length >= 3) host.runCatalogSearch(host.catalogQuery)
      }
    }

    RowLayout {
      Layout.fillWidth: true
      spacing: Style.space(8)

      TextField {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        placeholderText: catalog.t("integrate.catalogPlaceholder")
        text: host.catalogQuery
        foreground: host.fg
        accent: host.accentCol
        onTextChanged: {
          host.catalogQuery = text
          if (text.trim().length >= 3) catalogDebounce.restart()
          else {
            catalogDebounce.stop()
            if (text.trim().length === 0) host.catalogResults = []
          }
        }
        onAccepted: {
          catalogDebounce.stop()
          host.runCatalogSearch(text)
        }
      }

      Button {
        iconText: "󰍉"
        iconSize: Style.font.bodySmall
        text: host.catalogLoading ? catalog.t("integrate.searching") : catalog.t("integrate.searchBtn")
        fontSize: Style.font.bodySmall
        bordered: true
        enabled: host.catalogQuery.trim().length >= 2 && !host.catalogLoading
        onClicked: host.runCatalogSearch(host.catalogQuery)
      }
    }

    ColumnLayout {
      Layout.fillWidth: true
      visible: host.catalogResults && host.catalogResults.length > 0
      spacing: Style.space(4)

      Repeater {
        model: host.catalogResults || []
        delegate: Rectangle {
          required property var modelData
          Layout.fillWidth: true
          implicitHeight: catRow.implicitHeight + Style.space(12)
          radius: Style.cornerRadius
          color: host.subtleFill
          border.width: 1
          border.color: host.borderHairline

          RowLayout {
            id: catRow
            anchors.fill: parent
            anchors.margins: Style.space(6)
            spacing: Style.space(8)

            ColumnLayout {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              spacing: Style.space(1)
              Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                elide: Text.ElideRight
                text: (modelData.name || "") + "  ·  " + (modelData.repo || "")
                textFormat: Text.PlainText
                font.family: host.fontFam
                font.pixelSize: Style.font.bodySmall
                font.weight: Font.DemiBold
                color: host.fg
              }
              Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                elide: Text.ElideRight
                visible: !!modelData.description
                text: modelData.description || ""
                textFormat: Text.PlainText
                font.family: host.fontFam
                font.pixelSize: Style.font.caption
                color: host.fgDim
              }
            }

            Button {
              text: catalog.t("integrate.selectCatalog")
              fontSize: Style.font.caption
              horizontalPadding: Style.space(8)
              verticalPadding: Style.space(4)
              bordered: true
              accent: host.accentCol
              onClicked: {
                var spec = (modelData.kind || "github") + ":" + (modelData.repo || "")
                host.addSourceInput = spec
                host.runPreview(spec)
              }
            }
          }
        }
      }
    }

    // Friendly drop target hint when idle
    Rectangle {
      Layout.fillWidth: true
      visible: host.previewData === null
      implicitHeight: Style.space(66)
      radius: Style.cornerRadius
      color: host.subtleFill
      border.width: 1
      border.color: host.borderHairline

      RowLayout {
        anchors.centerIn: parent
        width: Math.min(parent.width - Style.space(24), Style.space(520))
        spacing: Style.space(8)
        Item { Layout.fillWidth: true }
        Text {
          text: "󰇚"
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.icon * 1.1
          color: host.fgDim
        }
        Text {
          text: catalog.t(host.addSourceInput.trim() && !host.canPreviewInput(host.addSourceInput) ? "integrate.direct" : "integrate.dropHint")
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.bodySmall
          color: host.fgDim
        }
        Item { Layout.fillWidth: true }
      }
    }

    // Native Omarchy Toggle rows — clean, readable, zero overflow
    Toggle {
      Layout.fillWidth: true
      label: catalog.t("integrate.inPlace")
      description: catalog.t("integrate.inPlaceDesc")
      checked: host.addInPlace
      foreground: host.fg
      accent: host.accentCol
      titleSize: Style.font.body
      onClicked: host.addInPlace = !host.addInPlace
    }

    Toggle {
      Layout.fillWidth: true
      label: catalog.t("integrate.sideBySide")
      description: catalog.t("integrate.sideBySideDesc")
      checked: host.addSideBySide
      foreground: host.fg
      accent: host.accentCol
      titleSize: Style.font.body
      onClicked: host.addSideBySide = !host.addSideBySide
    }

    Toggle {
      Layout.fillWidth: true
      label: catalog.t("integrate.allowUnverified")
      description: catalog.t("integrate.allowUnverifiedDesc")
      checked: host.addAllowUnverified
      foreground: host.fg
      accent: host.accentCol
      titleSize: Style.font.body
      onClicked: host.addAllowUnverified = !host.addAllowUnverified
    }

    RowLayout {
      Layout.fillWidth: true
      Layout.topMargin: Style.space(4)
      spacing: Style.space(8)

      Item { Layout.fillWidth: true }

      Button {
        text: catalog.t("editor.cancel")
        bordered: true
        onClicked: {
          host.previewData = null
          host.addAllowUnverified = false
          host.addSideBySide = false
          host.openView("library")
        }
      }

      Button {
        iconText: "󰐕"
        text: catalog.t("integrate.confirm")
        bordered: true
        selected: true
        accent: host.accentCol
        foreground: host.accentCol
        enabled: host.addSourceInput.trim().length > 0 && (host.canPreviewInput(host.addSourceInput) || host.addAllowUnverified)
        onClicked: {
          var svc = host.service ? host.service() : Store.service()
          if (svc) {
            svc.integrateSource(host.addSourceInput.trim(), host.addInPlace, "", host.addAllowUnverified, host.addSideBySide)
          }
          host.addSourceInput = ""
          host.addAllowUnverified = false
          host.addSideBySide = false
          host.previewData = null
          host.openView("library")
        }
      }
    }
  }
}
