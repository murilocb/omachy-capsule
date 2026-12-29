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
  id: settingsPage
  property bool omitEnv: true
  Layout.fillWidth: true
  Layout.fillHeight: true
  visible: !host.cliMissing && host.activeView === "settings"
  spacing: Style.space(10)

  function resolveService(actionName) {
    var svc = host.service ? host.service() : Store.service()
    if (!svc) {
      console.warn("Capsule: service unavailable for", actionName)
      var msg = catalog.t("service.requireCli")
      if (host.reportError) host.reportError(msg)
      else Store.setError(msg)
    }
    return svc
  }

  Item {
    id: settingsScrollWrap
    Layout.fillWidth: true
    Layout.fillHeight: true

    readonly property bool hasOverflow: settingsFlick.contentHeight > settingsFlick.height + 2

    Flickable {
      id: settingsFlick
      anchors.fill: parent
      contentWidth: width
      contentHeight: settingsPageCol.implicitHeight
      clip: true
      boundsBehavior: Flickable.StopAtBounds

      ColumnLayout {
        id: settingsPageCol
        width: settingsFlick.width - (settingsScrollWrap.hasOverflow ? Style.space(8) : 0)
        spacing: Style.space(10)

        PanelSectionHeader {
          text: catalog.t("settings.generalSection")
          foreground: host.fg
        }

        RowLayout {
          Layout.fillWidth: true
          spacing: Style.space(8)
          TextField {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            placeholderText: catalog.t("settings.dir")
            text: host.setDir
            foreground: host.fg
            accent: host.accentCol
            onTextChanged: host.setDir = text
          }
          TextField {
            Layout.preferredWidth: Style.space(120)
            Layout.minimumWidth: Style.space(90)
            placeholderText: catalog.t("settings.interval")
            text: host.setInterval
            foreground: host.fg
            accent: host.accentCol
            onTextChanged: host.setInterval = text
          }
        }

        GridLayout {
          Layout.fillWidth: true
          columns: 2
          columnSpacing: Style.space(14)
          rowSpacing: Style.space(6)

          RowLayout {
            Layout.fillWidth: true
            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              elide: Text.ElideRight
              text: catalog.t("settings.autoCheck")
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.bodySmall
              color: host.fg
            }
            ToggleSwitch {
              checked: host.setAutoCheck
              onToggled: host.setAutoCheck = !host.setAutoCheck
            }
          }

          RowLayout {
            Layout.fillWidth: true
            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              elide: Text.ElideRight
              text: catalog.t("settings.notify")
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.bodySmall
              color: host.fg
            }
            ToggleSwitch {
              checked: host.setNotify
              onToggled: host.setNotify = !host.setNotify
            }
          }

          RowLayout {
            Layout.fillWidth: true
            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              elide: Text.ElideRight
              text: catalog.t("settings.keepBackup")
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.bodySmall
              color: host.fg
            }
            ToggleSwitch {
              checked: host.setKeepBackup
              onToggled: host.setKeepBackup = !host.setKeepBackup
            }
          }

          RowLayout {
            Layout.fillWidth: true
            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              elide: Text.ElideRight
              text: catalog.t("settings.symlinks")
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.bodySmall
              color: host.fg
            }
            ToggleSwitch {
              checked: host.setSymlinks
              onToggled: host.setSymlinks = !host.setSymlinks
            }
          }

          RowLayout {
            Layout.fillWidth: true
            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              elide: Text.ElideRight
              text: catalog.t("settings.watchFolder")
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.bodySmall
              color: host.fg
            }
            ToggleSwitch {
              checked: host.setWatchFolder
              onToggled: host.setWatchFolder = !host.setWatchFolder
            }
          }
        }

        PanelSeparator { Layout.fillWidth: true }

        PanelSectionHeader {
          text: catalog.t("settings.tokensSection")
          foreground: host.fg
        }

        RowLayout {
          Layout.fillWidth: true
          spacing: Style.space(6)
          TextField {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            password: true
            placeholderText: catalog.t(!!host.setHasGithubToken && !host.setClearGithubToken ? "settings.githubTokenSet" : "settings.githubToken")
            text: host.setGithubToken || ""
            foreground: host.fg
            accent: host.accentCol
            onTextChanged: {
              if (host.setGithubToken !== undefined) host.setGithubToken = text
              if (text.length > 0 && host.setClearGithubToken !== undefined) host.setClearGithubToken = false
            }
          }
          Button {
            visible: !!host.setHasGithubToken && !host.setClearGithubToken && (host.setGithubToken || "").length === 0
            text: catalog.t("settings.clearToken")
            fontSize: Style.font.caption
            foreground: host.urgentCol
            bordered: true
            onClicked: { if (host.setClearGithubToken !== undefined) host.setClearGithubToken = true }
          }
        }

        RowLayout {
          Layout.fillWidth: true
          spacing: Style.space(6)
          TextField {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            password: true
            placeholderText: catalog.t(!!host.setHasGitlabToken && !host.setClearGitlabToken ? "settings.gitlabTokenSet" : "settings.gitlabToken")
            text: host.setGitlabToken || ""
            foreground: host.fg
            accent: host.accentCol
            onTextChanged: {
              if (host.setGitlabToken !== undefined) host.setGitlabToken = text
              if (text.length > 0 && host.setClearGitlabToken !== undefined) host.setClearGitlabToken = false
            }
          }
          Button {
            visible: !!host.setHasGitlabToken && !host.setClearGitlabToken && (host.setGitlabToken || "").length === 0
            text: catalog.t("settings.clearToken")
            fontSize: Style.font.caption
            foreground: host.urgentCol
            bordered: true
            onClicked: { if (host.setClearGitlabToken !== undefined) host.setClearGitlabToken = true }
          }
        }

        PanelSeparator { Layout.fillWidth: true }

        PanelSectionHeader {
          text: catalog.t("settings.maintenanceSection")
          foreground: host.fg
        }

        Rectangle {
          Layout.fillWidth: true
          implicitHeight: maintRow.implicitHeight + Style.space(16)
          radius: Style.cornerRadius
          color: host.subtleFill
          border.width: 1
          border.color: host.borderHairline

          RowLayout {
            id: maintRow
            anchors.fill: parent
            anchors.margins: Style.space(8)
            spacing: Style.space(8)

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              elide: Text.ElideRight
              text: catalog.t("settings.storage")
                .arg(Store.formatBytes(host.appsTotalBytes))
                .arg(String(host.backupsCount))
                .arg(Store.formatBytes(host.backupsTotalBytes))
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.bodySmall
              color: host.fgDim
            }

            Button {
              iconText: "󰁨"
              iconSize: Style.font.bodySmall
              text: catalog.t("settings.doctor")
              fontSize: Style.font.bodySmall
              bordered: true
              accent: host.accentCol
              onClicked: {
                if (host.runDoctor) { host.runDoctor(true, true); return }
                var svc = settingsPage.resolveService("doctor")
                if (svc) svc.runDoctor(true, true)
              }
            }

            Button {
              iconText: "󰕥"
              iconSize: Style.font.bodySmall
              text: catalog.t("settings.verify")
              fontSize: Style.font.bodySmall
              bordered: true
              onClicked: {
                var svc = settingsPage.resolveService("verify")
                if (svc) svc.verifyLibrary()
              }
            }

            Button {
              visible: host.backupsCount > 0
              iconText: "󰆴"
              iconSize: Style.font.bodySmall
              text: catalog.t("settings.clearBackups")
              fontSize: Style.font.bodySmall
              foreground: host.urgentCol
              accent: host.urgentCol
              bordered: true
              onClicked: {
                if (host.cleanupBackups) { host.cleanupBackups(); return }
                var svc = settingsPage.resolveService("cleanup-backups")
                if (svc) svc.cleanupBackups()
              }
            }
          }
        }

        Rectangle {
          Layout.fillWidth: true
          implicitHeight: daemonRow.implicitHeight + Style.space(16)
          radius: Style.cornerRadius
          color: host.subtleFill
          border.width: 1
          border.color: host.borderHairline

          RowLayout {
            id: daemonRow
            anchors.fill: parent
            anchors.margins: Style.space(8)
            spacing: Style.space(8)

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              elide: Text.ElideRight
              text: catalog.t(!!host.daemonInstalled ? "settings.daemonActive" : "settings.daemonInactive")
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.bodySmall
              color: !!host.daemonInstalled ? host.accentCol : host.fgDim
            }

            Button {
              iconText: !!host.daemonInstalled ? "󰓛" : "󰐊"
              iconSize: Style.font.bodySmall
              text: catalog.t(!!host.daemonInstalled ? "settings.daemonDisable" : "settings.daemonEnable")
              fontSize: Style.font.bodySmall
              bordered: true
              accent: !!host.daemonInstalled ? host.urgentCol : host.accentCol
              foreground: !!host.daemonInstalled ? host.urgentCol : host.fg
              onClicked: {
                var svc = settingsPage.resolveService("daemon")
                if (svc) {
                  svc.manageDaemon(!host.daemonInstalled, host.setWatchFolder)
                }
              }
            }
          }
        }

        Rectangle {
          Layout.fillWidth: true
          visible: !!host.verifySummary
          implicitHeight: verSummaryLbl.implicitHeight + Style.space(14)
          radius: Style.cornerRadius
          color: (host.verifySummary && host.verifySummary.failures > 0)
            ? Util.alpha(host.urgentCol, 0.12)
            : Util.alpha(host.accentCol, 0.10)
          border.width: 1
          border.color: (host.verifySummary && host.verifySummary.failures > 0)
            ? Util.alpha(host.urgentCol, 0.42)
            : Util.alpha(host.accentCol, 0.35)

          Text {
            id: verSummaryLbl
            anchors.fill: parent
            anchors.margins: Style.space(7)
            wrapMode: Text.WordWrap
            text: {
              var vs = host.verifySummary
              if (!vs) return ""
              if (vs.failures > 0) {
                return catalog.t("settings.verifyDetailFail")
                  .arg(String(vs.failures))
                  .arg((vs.failedApps || []).join(", "))
                  .arg(String(vs.signedCount || 0))
              }
              return catalog.t("settings.verifyDetailOk")
                .arg(String(vs.total || 0))
                .arg(String(vs.signedCount || 0))
            }
            textFormat: Text.PlainText
            font.family: host.fontFam
            font.pixelSize: Style.font.caption
            color: (host.verifySummary && host.verifySummary.failures > 0) ? host.urgentCol : host.fg
          }
        }

        PanelSectionHeader {
          text: catalog.t("settings.historySection")
          foreground: host.fg
        }

        Rectangle {
          Layout.fillWidth: true
          implicitHeight: histCol.implicitHeight + Style.space(14)
          radius: Style.cornerRadius
          color: host.subtleFill
          border.width: 1
          border.color: host.borderHairline

          ColumnLayout {
            id: histCol
            anchors.fill: parent
            anchors.margins: Style.space(7)
            spacing: Style.space(4)

            Text {
              visible: !host.historyList || host.historyList.length === 0
              Layout.fillWidth: true
              text: catalog.t("settings.historyEmpty")
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              color: host.fgDim
            }

            Repeater {
              model: host.historyList || []
              delegate: RowLayout {
                required property var modelData
                Layout.fillWidth: true
                spacing: Style.space(6)

                Text {
                  Layout.fillWidth: true
                  Layout.minimumWidth: 0
                  elide: Text.ElideRight
                  text: String(modelData.app_id || "") + "  " +
                    String(modelData.from_version || "?") + " → " + String(modelData.to_version || "?") +
                    (modelData.used_delta && (modelData.bytes_saved || 0) > 0
                      ? (" · " + catalog.t("settings.historySaved").arg(Store.formatBytes(modelData.bytes_saved)))
                      : "")
                  textFormat: Text.PlainText
                  font.family: host.fontFam
                  font.pixelSize: Style.font.caption
                  color: host.fg
                }

                Text {
                  text: (modelData.verification || "none") + (modelData.created_at ? (" · " + String(modelData.created_at).slice(0, 10)) : "")
                  textFormat: Text.PlainText
                  font.family: host.fontFam
                  font.pixelSize: Style.font.caption
                  color: host.fgDim
                }
              }
            }
          }
        }

        PanelSectionHeader {
          text: catalog.t("settings.backupSection")
          foreground: host.fg
        }


        Toggle {
          Layout.fillWidth: true
          label: catalog.t("settings.omitEnv")
          checked: settingsPage.omitEnv
          foreground: host.fg
          accent: host.accentCol
          titleSize: Style.font.body
          onClicked: settingsPage.omitEnv = !settingsPage.omitEnv
        }
        Flow {
          Layout.fillWidth: true
          spacing: Style.space(8)

          Button {
            iconText: "󰈇"
            iconSize: Style.font.bodySmall
            text: catalog.t("settings.exportLib")
            fontSize: Style.font.bodySmall
            bordered: true
            onClicked: {
              var svc = settingsPage.resolveService("export")
              if (svc) svc.exportLibrary("", settingsPage.omitEnv)
            }
          }

          Button {
            iconText: "󰈆"
            iconSize: Style.font.bodySmall
            text: catalog.t("settings.importLib")
            fontSize: Style.font.bodySmall
            bordered: true
            onClicked: host.startFilePick("import", "", "")
          }

          Button {
            iconText: "󰋺"
            iconSize: Style.font.bodySmall
            text: catalog.t("settings.importLegacy")
            fontSize: Style.font.bodySmall
            bordered: true
            onClicked: {
              var svc = settingsPage.resolveService("sync-legacy")
              if (svc) svc.syncFolder(true)
            }
          }
        }
      }
    }

    EdgeMist {
      anchors.bottom: parent.bottom
      anchors.left: parent.left
      anchors.right: parent.right
      height: Style.space(18)
      edge: "bottom"
      tint: Commons.Color.popups.background
      visible: settingsScrollWrap.hasOverflow && (settingsFlick.contentY + settingsFlick.height) < (settingsFlick.contentHeight - 2)
    }
  }

  RowLayout {
    Layout.fillWidth: true
    spacing: Style.space(8)
    Item { Layout.fillWidth: true }
    Button {
      text: catalog.t("editor.cancel")
      bordered: true
      onClicked: host.openView("library")
    }
    Button {
      iconText: "󰄬"
      text: catalog.t("settings.save")
      bordered: true
      selected: true
      accent: host.accentCol
      foreground: host.accentCol
      onClicked: {
        var svc = settingsPage.resolveService("save-settings")
        if (svc) {
          var payload = {
            appimages_dir: host.setDir.trim(),
            auto_check_enabled: host.setAutoCheck,
            check_interval_minutes: parseInt(host.setInterval, 10) || 360,
            notify_updates: host.setNotify,
            keep_backup: host.setKeepBackup,
            create_symlinks: host.setSymlinks,
            watch_folder: host.setWatchFolder
          }
          if (host.setClearGithubToken) payload.github_token = ""
          else if (host.setGithubToken.trim().length > 0) payload.github_token = host.setGithubToken.trim()
          if (host.setClearGitlabToken) payload.gitlab_token = ""
          else if (host.setGitlabToken.trim().length > 0) payload.gitlab_token = host.setGitlabToken.trim()
          svc.saveGlobalSettings(payload)
        }
        host.setGithubToken = ""
        host.setGitlabToken = ""
        host.setClearGithubToken = false
        host.setClearGitlabToken = false
        host.openView("library")
      }
    }
  }
}
