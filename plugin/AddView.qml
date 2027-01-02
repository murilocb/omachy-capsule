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
        text: host.previewLoading ? catalog.t("integrate.previewing") : catalog.t("integrate.preview")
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

    Rectangle {
      Layout.fillWidth: true
      visible: host.previewLoading && host.previewData === null
      implicitHeight: Math.max(Style.space(66), previewLoadingRow.implicitHeight + Style.space(24))
      radius: Style.cornerRadius
      color: Util.alpha(host.accentCol, 0.08)
      border.width: 1
      border.color: Util.alpha(host.accentCol, 0.32)

      RowLayout {
        id: previewLoadingRow
        anchors.fill: parent
        anchors.margins: Style.space(12)
        spacing: Style.space(8)
        Text {
          text: "󰔪"
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.icon * 1.1
          color: host.accentCol
        }
        Text {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          wrapMode: Text.WordWrap
          text: {
            var s = host.addSourceInput.trim()
            var isRepo = /^(?:https?:\/\/|(?:github|gitlab|codeberg):|[^/.~][^/]*(?:\/[^/]+){1,7}$)/i.test(s)
            return catalog.t(isRepo ? "integrate.previewingDetail" : "integrate.previewingLocal")
          }
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.bodySmall
          color: host.fg
        }
      }
    }

    Rectangle {
      Layout.fillWidth: true
      visible: !host.previewLoading && host.previewData === null
      implicitHeight: Math.max(Style.space(66), idleHintRow.implicitHeight + Style.space(24))
      radius: Style.cornerRadius
      color: host.subtleFill
      border.width: 1
      border.color: host.borderHairline

      RowLayout {
        id: idleHintRow
        anchors.fill: parent
        anchors.margins: Style.space(12)
        spacing: Style.space(8)
        Text {
          text: "󰇚"
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.icon * 1.1
          color: host.fgDim
        }
        Text {
          Layout.fillWidth: true
          Layout.minimumWidth: 0
          wrapMode: Text.WordWrap
          text: catalog.t(host.addSourceInput.trim() && !host.canPreviewInput(host.addSourceInput) ? "integrate.direct" : "integrate.dropHint")
          textFormat: Text.PlainText
          font.family: host.fontFam
          font.pixelSize: Style.font.bodySmall
          color: host.fgDim
        }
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
          if (!svc) {
            var msg = catalog.t("service.requireCli")
            if (host.reportError) host.reportError(msg)
            else Store.setError(msg)
            return
          }
          svc.integrateSource(host.addSourceInput.trim(), host.addInPlace, "", host.addAllowUnverified, false)
          host.addSourceInput = ""
          host.addAllowUnverified = false
          host.previewData = null
          host.openView("library")
        }
      }
    }
  }
}
