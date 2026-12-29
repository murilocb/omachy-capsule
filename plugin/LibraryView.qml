import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "lib/Store.js" as Store

Item {
  required property var host
  required property var catalog
  id: libraryPage
  property alias searchInput: searchField
  readonly property bool canLaunch: !!host.selectedApp && host.selectedApp.file_exists !== false

  function ensureSelectedVisible() {
    if (listFlick.count > 0) listFlick.positionViewAtIndex(host.selectedIndex, ListView.Contain)
  }

  Connections {
    target: libraryPage.host
    function onActiveFilterChanged() { listFlick.positionViewAtBeginning() }
    function onFilterQueryChanged() { listFlick.positionViewAtBeginning() }
    function onInspectorTabChanged() { inspectorFlick.contentY = 0 }
    function onSelectedAppIdChanged() { inspectorFlick.contentY = 0 }
    function onItemsRevisionChanged() { Qt.callLater(libraryPage.ensureSelectedVisible) }
  }

  Layout.fillWidth: true
  Layout.fillHeight: true
  visible: !host.cliMissing && host.activeView === "library"

  // Empty library state
  ColumnLayout {
    anchors.centerIn: parent
    width: Math.min(parent.width - Style.space(32), Style.space(420))
    visible: host.items.length === 0
    spacing: Style.space(10)

    Text {
      Layout.alignment: Qt.AlignHCenter
      text: "\uf487"
      textFormat: Text.PlainText
      font.family: host.fontFam
      font.pixelSize: Style.font.icon * 2.0
      color: host.fgDim
    }
    Text {
      Layout.fillWidth: true
      horizontalAlignment: Text.AlignHCenter
      text: catalog.t(host.libraryLoaded ? "panel.emptyTitle" : "bar.loading")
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
      visible: host.libraryLoaded
      text: catalog.t("panel.emptyHint")
      textFormat: Text.PlainText
      font.family: host.fontFam
      font.pixelSize: Style.font.bodySmall
      color: host.fgDim
    }
    RowLayout {
      visible: host.libraryLoaded
      Layout.alignment: Qt.AlignHCenter
      spacing: Style.space(8)
      Button {
        iconText: "󰐕"
        text: catalog.t("nav.add")
        bordered: true
        accent: host.accentCol
        onClicked: host.openView("add")
      }
      Button {
        iconText: "󰑐"
        text: catalog.t("panel.sync")
        bordered: true
        onClicked: {
          var svc = host.service ? host.service() : Store.service()
          if (svc) svc.syncFolder(false)
        }
      }
    }
  }

  // Master-Detail split layout
  RowLayout {
    id: splitRow
    anchors.fill: parent
    visible: host.items.length > 0
    spacing: Style.space(12)

    // ---- LEFT PANE: Search + Filter Chips + App List --------------
    ColumnLayout {
      readonly property int paneW: Math.max(Style.space(240), Math.round(splitRow.width * 0.45))
      Layout.preferredWidth: paneW
      Layout.minimumWidth: paneW
      Layout.maximumWidth: paneW
      Layout.fillWidth: false
      Layout.fillHeight: true
      spacing: Style.space(8)

      TextField {
        id: searchField
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        placeholderText: catalog.t("panel.searchPlaceholder")
        text: host.filterQuery
        trailingPadding: text.length ? Style.space(32) : 0
        PanelActionButton {
          anchors.right: parent.right
          anchors.rightMargin: Style.space(3)
          anchors.verticalCenter: parent.verticalCenter
          visible: searchField.text.length > 0
          iconText: "󰅖"
          tooltipText: catalog.t("panel.clearSearch")
          foreground: host.fgDim
          onClicked: { host.filterQuery = ""; searchField.forceActiveFocus() }
        }
        foreground: host.fg
        accent: host.accentCol
        onTextChanged: {
          host.filterQuery = text
          host.selectedIndex = 0
        }
        Keys.onDownPressed: {
          if (host.filteredItems.length > 0) {
            host.selectedIndex = Math.min(host.filteredItems.length - 1, host.selectedIndex + 1)
            libraryPage.ensureSelectedVisible()
          }
        }
        Keys.onUpPressed: {
          host.selectedIndex = Math.max(0, host.selectedIndex - 1)
          libraryPage.ensureSelectedVisible()
        }
        Keys.onPressed: function(ev) {
          if (ev.key !== Qt.Key_PageDown && ev.key !== Qt.Key_PageUp) return
          var delta = ev.key === Qt.Key_PageDown ? listFlick.pageSize : -listFlick.pageSize
          host.selectedIndex = Math.max(0, Math.min(listFlick.count - 1, host.selectedIndex + delta))
          libraryPage.ensureSelectedVisible()
          ev.accepted = true
        }
        Keys.onReturnPressed: function(ev) {
          if (libraryPage.canLaunch) {
            var svc = host.service ? host.service() : Store.service()
            if (svc) svc.launchApp(host.selectedApp.id, (ev.modifiers & Qt.ShiftModifier) !== 0)
            host.dismissIfUnpinned()
          }
        }
      }

      Flow {
        Layout.fillWidth: true
        spacing: Style.space(4)

        Button {
          text: catalog.t("filter.all") + " (" + String(Math.max(0, host.items.length - host.hiddenCount)) + ")"
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.activeFilter === "all"
          foreground: host.activeFilter === "all" ? host.accentCol : host.fgDim
          accent: host.accentCol
          onClicked: { host.activeFilter = "all"; host.selectedIndex = 0 }
        }

        Button {
          visible: host.favoritesCount > 0 || host.activeFilter === "favorites"
          iconText: "󰓎"
          iconSize: Style.font.caption
          text: String(host.favoritesCount)
          tooltipText: catalog.t("filter.favorites")
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.activeFilter === "favorites"
          foreground: host.activeFilter === "favorites" ? host.accentCol : host.fgDim
          accent: host.accentCol
          onClicked: {
            host.activeFilter = host.activeFilter === "favorites" ? "all" : "favorites"
            host.selectedIndex = 0
          }
        }

        Button {
          visible: host.runningCount > 0 || host.activeFilter === "running"
          iconText: "󰐊"
          iconSize: Style.font.caption
          text: catalog.t("filter.running") + " (" + String(host.runningCount) + ")"
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.activeFilter === "running"
          foreground: host.activeFilter === "running" ? host.okCol : host.fgDim
          accent: host.okCol
          onClicked: {
            host.activeFilter = host.activeFilter === "running" ? "all" : "running"
            host.selectedIndex = 0
          }
        }

        Button {
          visible: host.updateCount > 0 || host.activeFilter === "updates"
          iconText: "󰇚"
          iconSize: Style.font.caption
          text: catalog.t("filter.updates") + " (" + String(host.updateCount) + ")"
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.activeFilter === "updates"
          foreground: host.warningCol
          accent: host.warningCol
          onClicked: {
            host.activeFilter = host.activeFilter === "updates" ? "all" : "updates"
            host.selectedIndex = 0
          }
        }

        Button {
          visible: host.noSourceCount > 0 || host.activeFilter === "no_source"
          text: catalog.t("filter.noSource") + " (" + String(host.noSourceCount) + ")"
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.activeFilter === "no_source"
          foreground: host.activeFilter === "no_source" ? host.accentCol : host.fgDim
          accent: host.accentCol
          onClicked: {
            host.activeFilter = host.activeFilter === "no_source" ? "all" : "no_source"
            host.selectedIndex = 0
          }
        }

        Button {
          visible: host.pinnedCount > 0 || host.activeFilter === "pinned"
          iconText: "󰐃"
          iconSize: Style.font.caption
          text: catalog.t("filter.pinned") + " (" + String(host.pinnedCount) + ")"
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.activeFilter === "pinned"
          foreground: host.activeFilter === "pinned" ? host.accentCol : host.fgDim
          accent: host.accentCol
          onClicked: {
            host.activeFilter = host.activeFilter === "pinned" ? "all" : "pinned"
            host.selectedIndex = 0
          }
        }

        Button {
          visible: host.sandboxedCount > 0 || host.activeFilter === "sandboxed"
          iconText: "󰒃"
          iconSize: Style.font.caption
          text: catalog.t("filter.sandboxed") + " (" + String(host.sandboxedCount) + ")"
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.activeFilter === "sandboxed"
          foreground: host.activeFilter === "sandboxed" ? host.accentCol : host.fgDim
          accent: host.accentCol
          onClicked: {
            host.activeFilter = host.activeFilter === "sandboxed" ? "all" : "sandboxed"
            host.selectedIndex = 0
          }
        }

        Button {
          visible: host.errorCount > 0 || host.activeFilter === "errors"
          iconText: "󰀪"
          iconSize: Style.font.caption
          text: catalog.t("filter.errors") + " (" + String(host.errorCount) + ")"
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.activeFilter === "errors"
          foreground: host.urgentCol
          accent: host.urgentCol
          onClicked: {
            host.activeFilter = host.activeFilter === "errors" ? "all" : "errors"
            host.selectedIndex = 0
          }
        }

        Button {
          visible: host.hiddenCount > 0 || host.activeFilter === "hidden"
          iconText: "󰈉"
          iconSize: Style.font.caption
          text: catalog.t("filter.hidden") + " (" + String(host.hiddenCount) + ")"
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.activeFilter === "hidden"
          foreground: host.activeFilter === "hidden" ? host.accentCol : host.fgDim
          accent: host.accentCol
          onClicked: {
            host.activeFilter = host.activeFilter === "hidden" ? "all" : "hidden"
            host.selectedIndex = 0
          }
        }

        Button {
          iconText: "󰒺"
          iconSize: Style.font.caption
          text: host.sortMode === "recent" ? catalog.t("sort.recent")
              : host.sortMode === "most_used" ? catalog.t("sort.most_used")
              : host.sortMode === "size" ? catalog.t("sort.size")
              : host.sortMode === "updated" ? catalog.t("sort.updated")
              : catalog.t("sort.name")
          tooltipText: catalog.t("sort.tooltip")
          fontSize: Style.font.caption
          horizontalPadding: Style.space(7)
          verticalPadding: Style.space(3)
          bordered: true
          selected: host.sortMode !== "name"
          foreground: host.sortMode !== "name" ? host.accentCol : host.fgDim
          accent: host.accentCol
          onClicked: host.cycleSortMode()
        }
      }

      // No filter matches
      Item {
        Layout.fillWidth: true
        Layout.fillHeight: true
        visible: host.filteredItems.length === 0

        ColumnLayout {
          anchors.centerIn: parent
          spacing: Style.space(10)
          Text {
            Layout.alignment: Qt.AlignHCenter
            text: catalog.t("panel.noMatches")
            textFormat: Text.PlainText
            font.family: host.fontFam
            font.pixelSize: Style.font.bodySmall
            color: host.fgDim
          }
          Button {
            Layout.alignment: Qt.AlignHCenter
            text: catalog.t("panel.resetFilters")
            bordered: true
            onClicked: {
              host.filterQuery = ""
              host.activeFilter = "all"
              searchField.forceActiveFocus()
            }
          }
        }
      }

      // Scrollable App List with EdgeMist + slim scrollbar
      Item {
        id: listContainer
        Layout.fillWidth: true
        Layout.fillHeight: true
        visible: host.filteredItems.length > 0

        readonly property bool hasOverflow: listFlick.contentHeight > listFlick.height + 2

        ListView {
          id: listFlick
          anchors.fill: parent
          clip: true
          boundsBehavior: Flickable.StopAtBounds
          spacing: Style.space(4)
          reuseItems: true
          cacheBuffer: Style.space(90)
          model: host.filteredItems
          currentIndex: -1
          readonly property int pageSize: Math.max(1, Math.floor(height * count / Math.max(1, contentHeight)))
          readonly property real scrollOffset: contentY - originY

          delegate: CursorSurface {
            id: rowCard
            required property var modelData
            required property int index

            readonly property bool isSelected: host.selectedIndex === index
            readonly property var job: host.activeJobs[modelData.id] || null

            width: listFlick.width - (listContainer.hasOverflow ? Style.space(8) : 0)
            implicitHeight: rowLayout.implicitHeight + Style.space(12)
            hasCursor: rowMouse.containsMouse
            current: isSelected
            bordered: true
            foreground: host.fg
            accent: host.accentCol

            MouseArea {
              id: rowMouse
              anchors.fill: parent
              hoverEnabled: true
              acceptedButtons: Qt.LeftButton | Qt.RightButton
              cursorShape: Qt.PointingHandCursor
              onClicked: function(ev) {
                host.selectedIndex = rowCard.index
                if (ev.button === Qt.RightButton) {
                  host.inspectorTab = "overview"
                }
              }
              onDoubleClicked: function(ev) {
                if (ev.button !== Qt.LeftButton || modelData.file_exists === false) return
                var svc = host.service ? host.service() : Store.service()
                if (svc) svc.launchApp(modelData.id, false)
                host.dismissIfUnpinned()
              }
            }

            RowLayout {
              id: rowLayout
              anchors.left: parent.left
              anchors.right: parent.right
              anchors.verticalCenter: parent.verticalCenter
              anchors.leftMargin: Style.space(8)
              anchors.rightMargin: Style.space(6)
              spacing: Style.space(9)

              // Rounded icon backdrop
              Rectangle {
                Layout.preferredWidth: Style.space(34)
                Layout.preferredHeight: Style.space(34)
                radius: Style.cornerRadius
                color: Util.alpha(host.fg, 0.08)
                border.width: 1
                border.color: Util.alpha(host.fg, 0.10)

                Image {
                  id: rowIcon
                  anchors.fill: parent
                  anchors.margins: Style.space(3)
                  visible: !!modelData.icon_path && status === Image.Ready
                  source: modelData.icon_path
                    ? ("file://" + modelData.icon_path + (modelData.updated_at ? ("?v=" + modelData.updated_at) : ""))
                    : ""
                  fillMode: Image.PreserveAspectFit
                  asynchronous: true
                  smooth: true
                  cache: false
                  sourceSize.width: 64
                  sourceSize.height: 64
                }

                Text {
                  anchors.centerIn: parent
                  visible: !rowIcon.visible
                  text: "\uf487"
                  textFormat: Text.PlainText
                  font.family: host.fontFam
                  font.pixelSize: Style.font.icon * 1.05
                  color: host.fgDim
                }

                Rectangle {
                  visible: !!modelData.running
                  width: Style.space(8)
                  height: Style.space(8)
                  radius: width / 2
                  anchors.right: parent.right
                  anchors.bottom: parent.bottom
                  anchors.margins: -Style.space(1)
                  color: host.okCol
                  border.width: 1
                  border.color: Commons.Color.popups.background
                }
              }

              ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: Style.space(1)

                Text {
                  Layout.fillWidth: true
                  Layout.minimumWidth: 0
                  id: rowTitle
                  text: modelData.name || modelData.id
                  PanelToolTip {
                    visible: rowTitle.truncated && rowMouse.containsMouse
                    text: rowTitle.text
                  }
                  textFormat: Text.PlainText
                  elide: Text.ElideRight
                  font.family: host.fontFam
                  font.pixelSize: Style.font.body
                  font.weight: rowCard.isSelected ? Font.DemiBold : Font.Medium
                  color: modelData.file_exists === false ? host.urgentCol : host.fg
                }

                Text {
                  Layout.fillWidth: true
                  Layout.minimumWidth: 0
                  text: {
                    if (rowCard.job) {
                      return catalog.t("row.updating").arg(String(rowCard.job.percent || 0))
                    }
                    var parts = []
                    if (modelData.running) parts.push(catalog.t("row.running"))
                    if (modelData.version) parts.push(modelData.version)
                    if (modelData.update_source && modelData.update_source.pinned) parts.push(catalog.t("row.pinned"))
                    var sz = Store.formatBytes(modelData.size_bytes)
                    if (sz && sz !== "0 B") parts.push(sz)
                    if (modelData.file_exists === false) parts.push(catalog.t("row.missingFile"))
                    return parts.join(" · ")
                  }
                  textFormat: Text.PlainText
                  elide: Text.ElideRight
                  font.family: host.fontFam
                  font.pixelSize: Style.font.caption
                  color: rowCard.job ? host.accentCol : (modelData.running ? host.okCol : host.fgDim)
                }
              }

              PanelActionButton {
                Layout.alignment: Qt.AlignVCenter
                visible: !!modelData.update_available
                enabled: !rowCard.job
                iconText: "󰇚"
                tooltipText: catalog.t(modelData.version_differs ? "row.different" : "row.update")
                foreground: host.warningCol
                onClicked: {
                  var svc = host.service ? host.service() : Store.service()
                  if (svc) svc.queueUpdate(modelData.id, false)
                }
              }

              PanelActionButton {
                Layout.alignment: Qt.AlignVCenter
                iconText: modelData.favorite ? "󰓎" : "󰓒"
                tooltipText: catalog.t("row.favorite")
                foreground: modelData.favorite ? host.accentCol : host.fgFaint
                hoverColor: host.accentCol
                onClicked: {
                  var svc = host.service ? host.service() : Store.service()
                  if (svc) svc.toggleFavorite(modelData.id, modelData.name, !modelData.favorite)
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
          visible: listContainer.hasOverflow && listFlick.scrollOffset > 2
        }

        EdgeMist {
          anchors.bottom: parent.bottom
          anchors.left: parent.left
          anchors.right: parent.right
          height: Style.space(22)
          edge: "bottom"
          tint: Commons.Color.popups.background
          visible: listContainer.hasOverflow && (listFlick.scrollOffset + listFlick.height) < (listFlick.contentHeight - 2)
        }

        Rectangle {
          visible: listContainer.hasOverflow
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
            y: listFlick.contentHeight > 0
              ? Math.max(0, Math.min(parent.height - height, (listFlick.scrollOffset / listFlick.contentHeight) * parent.height))
              : 0
            height: listFlick.contentHeight > 0
              ? Math.max(Style.space(24), (listFlick.height / listFlick.contentHeight) * parent.height)
              : parent.height
          }
        }
      }
    }

    // Vertical hairline separator
    Rectangle {
      Layout.fillHeight: true
      Layout.preferredWidth: 1
      Layout.minimumWidth: 1
      Layout.maximumWidth: 1
      color: host.borderHairline
    }

    // ---- RIGHT PANE: SELECTED APP INSPECTOR -----------------------
    Item {
      Layout.fillWidth: true
      Layout.minimumWidth: 0
      Layout.fillHeight: true
      clip: true

      Text {
        anchors.centerIn: parent
        width: parent.width - Style.space(24)
        visible: host.selectedApp === null
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        text: catalog.t("inspector.selectPrompt")
        textFormat: Text.PlainText
        font.family: host.fontFam
        font.pixelSize: Style.font.bodySmall
        color: host.fgDim
      }

      ColumnLayout {
        anchors.fill: parent
        visible: host.selectedApp !== null
        spacing: Style.space(10)

        // Hero App Header
        RowLayout {
          Layout.fillWidth: true
          spacing: Style.space(12)

          Rectangle {
            Layout.preferredWidth: Style.space(52)
            Layout.preferredHeight: Style.space(52)
            radius: Style.cornerRadius
            color: Util.alpha(host.fg, 0.08)
            border.width: 1
            border.color: host.borderHairline

            Image {
              id: heroIcon
              anchors.fill: parent
              anchors.margins: Style.space(5)
              visible: host.selectedApp && !!host.selectedApp.icon_path && status === Image.Ready
              source: (host.selectedApp && host.selectedApp.icon_path)
                ? ("file://" + host.selectedApp.icon_path + (host.selectedApp.updated_at ? ("?v=" + host.selectedApp.updated_at) : ""))
                : ""
              fillMode: Image.PreserveAspectFit
              asynchronous: true
              smooth: true
              cache: false
              sourceSize.width: 128
              sourceSize.height: 128
            }

            Text {
              anchors.centerIn: parent
              visible: !heroIcon.visible
              text: "\uf487"
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.icon * 1.5
              color: host.fgDim
            }

            Rectangle {
              visible: host.selectedApp && !!host.selectedApp.running
              width: Style.space(10)
              height: Style.space(10)
              radius: width / 2
              anchors.right: parent.right
              anchors.bottom: parent.bottom
              anchors.margins: -Style.space(2)
              color: host.okCol
              border.width: 2
              border.color: Commons.Color.popups.background
            }
          }

          ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            spacing: Style.space(2)

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              text: host.selectedApp ? (host.selectedApp.name || host.selectedApp.id) : ""
              textFormat: Text.PlainText
              elide: Text.ElideRight
              font.family: host.fontFam
              font.pixelSize: Style.font.title
              font.weight: Font.DemiBold
              color: host.fg
            }

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              text: {
                if (!host.selectedApp) return ""
                var parts = []
                if (host.selectedApp.version) parts.push("v" + host.selectedApp.version)
                if (host.selectedApp.format) parts.push(host.selectedApp.format.replace("type2-", ""))
                var sz = Store.formatBytes(host.selectedApp.size_bytes)
                if (sz && sz !== "0 B") parts.push(sz)
                return parts.join(" · ")
              }
              textFormat: Text.PlainText
              elide: Text.ElideRight
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              color: host.fgDim
            }

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              visible: host.selectedApp && !!host.selectedApp.hidden
              text: "󰈉 " + catalog.t("row.hidden")
              textFormat: Text.PlainText
              elide: Text.ElideRight
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              color: host.fgDim
            }

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              visible: host.selectedApp && host.selectedApp.update_source && !!host.selectedApp.update_source.pinned
              text: "󰐃 " + catalog.t("row.pinned")
              textFormat: Text.PlainText
              elide: Text.ElideRight
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              color: host.fgDim
            }

            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              visible: host.selectedApp && !!host.selectedApp.update_available
              text: host.selectedApp && host.selectedApp.update_source
                ? ("󰇚 " + (host.selectedApp.version || "?") + " → " + (host.selectedApp.update_source.available_version || "latest"))
                : ""
              textFormat: Text.PlainText
              elide: Text.ElideRight
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              font.weight: Font.DemiBold
              color: host.warningCol
            }
          }
        }

        // Live Update Progress Bar
        ColumnLayout {
          Layout.fillWidth: true
          visible: host.selectedJob !== null
          spacing: Style.space(4)

          RowLayout {
            Layout.fillWidth: true
            spacing: Style.space(6)
            Text {
              Layout.fillWidth: true
              Layout.minimumWidth: 0
              text: host.selectedJob
                ? (host.selectedJob.message || catalog.t("row.updating").arg(String(host.selectedJob.percent || 0)))
                : ""
              textFormat: Text.PlainText
              elide: Text.ElideRight
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              color: host.accentCol
            }
            Text {
              visible: host.selectedJob && !!host.selectedJob.usedDelta
              text: catalog.t("row.delta")
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              color: host.okCol
            }
            Text {
              visible: host.selectedJob && (host.selectedJob.speedBps || 0) > 0
              text: {
                if (!host.selectedJob) return ""
                var spd = Store.formatSpeed(host.selectedJob.speedBps)
                var eta = Store.formatEta(host.selectedJob.etaSeconds)
                return eta ? (spd + " · " + eta) : spd
              }
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              color: host.fgDim
            }
            Text {
              text: host.selectedJob ? (String(host.selectedJob.percent || 0) + "%") : ""
              textFormat: Text.PlainText
              font.family: host.fontFam
              font.pixelSize: Style.font.caption
              color: host.fgDim
            }
            PanelActionButton {
              iconText: "󰅖"
              tooltipText: catalog.t("row.cancelUpdate")
              foreground: host.urgentCol
              onClicked: {
                var svc = host.service ? host.service() : Store.service()
                if (svc && host.selectedApp) svc.cancelUpdate(host.selectedApp.id)
              }
            }
          }

          Rectangle {
            Layout.fillWidth: true
            height: Style.space(5)
            radius: height / 2
            color: Util.alpha(host.fg, 0.12)

            Rectangle {
              height: parent.height
              radius: parent.radius
              color: host.accentCol
              width: parent.width * Math.max(0.03, Math.min(1.0, (host.selectedJob ? (host.selectedJob.percent || 0) : 0) / 100.0))
              Behavior on width {
                NumberAnimation {
                  duration: Style.duration(140)
                  easing.type: Easing.OutCubic
                }
              }
            }
          }
        }

        // Primary Action Buttons + Inspector Sub-tabs
        RowLayout {
          Layout.fillWidth: true
          spacing: Style.space(6)
          readonly property bool compact: width < Style.space(380) ||
            (host.selectedApp && host.selectedApp.running && host.selectedApp.update_available)
          id: primaryActions

          Button {
            enabled: libraryPage.canLaunch
            iconText: "󰐊"
            iconSize: Style.font.bodySmall
            tooltipText: catalog.t(host.selectedApp && host.selectedApp.running ? "row.focus" : "row.launch")
            text: primaryActions.compact ? "" : tooltipText
            fontSize: Style.font.bodySmall
            horizontalPadding: Style.space(12)
            verticalPadding: Style.space(5)
            bordered: true
            selected: true
            foreground: host.accentCol
            accent: host.accentCol
            onClicked: {
              var svc = host.service ? host.service() : Store.service()
              if (svc && host.selectedApp) svc.launchApp(host.selectedApp.id, false)
              host.dismissIfUnpinned()
            }
          }

          Button {
            visible: host.selectedApp && !!host.selectedApp.update_available && !host.selectedJob
            iconText: "󰇚"
            iconSize: Style.font.bodySmall
            text: catalog.t(host.selectedApp && host.selectedApp.version_differs ? "row.different" : "row.update")
            fontSize: Style.font.bodySmall
            horizontalPadding: Style.space(10)
            verticalPadding: Style.space(5)
            bordered: true
            foreground: host.warningCol
            accent: host.warningCol
            onClicked: {
              var svc = host.service ? host.service() : Store.service()
              if (svc && host.selectedApp) {
                svc.queueUpdate(host.selectedApp.id, false)
              }
            }
          }

          Button {
            visible: host.selectedApp && !!host.selectedApp.running
            iconText: "󰓛"
            iconSize: Style.font.bodySmall
            tooltipText: catalog.t("row.quit")
            text: primaryActions.compact ? "" : tooltipText
            fontSize: Style.font.bodySmall
            horizontalPadding: Style.space(10)
            verticalPadding: Style.space(5)
            bordered: true
            foreground: host.urgentCol
            accent: host.urgentCol
            onClicked: {
              var svc = host.service ? host.service() : Store.service()
              if (svc && host.selectedApp) svc.quitApp(host.selectedApp.id, host.selectedApp.name)
            }
          }

          Item { Layout.fillWidth: true }

          Button {
            text: catalog.t("inspector.overview")
            fontSize: Style.font.caption
            horizontalPadding: Style.space(8)
            verticalPadding: Style.space(4)
            bordered: true
            selected: host.inspectorTab === "overview"
            foreground: host.inspectorTab === "overview" ? host.accentCol : host.fgDim
            accent: host.accentCol
            onClicked: host.inspectorTab = "overview"
          }

          Button {
            iconText: "󰒓"
            iconSize: Style.font.caption
            tooltipText: catalog.t("inspector.config")
            text: primaryActions.compact ? "" : tooltipText
            fontSize: Style.font.caption
            horizontalPadding: Style.space(8)
            verticalPadding: Style.space(4)
            bordered: true
            selected: host.inspectorTab === "config"
            foreground: host.inspectorTab === "config" ? host.accentCol : host.fgDim
            accent: host.accentCol
            onClicked: {
              if (host.selectedApp) host.loadConfigFormFor(host.selectedApp)
              host.inspectorTab = "config"
            }
          }
        }

        PanelSeparator { Layout.fillWidth: true }

        // Scrollable Inspector Content Area (Overview or Configure)
        Item {
          id: inspectorScrollContainer
          Layout.fillWidth: true
          Layout.fillHeight: true

          readonly property bool hasOverflow: inspectorFlick.contentHeight > inspectorFlick.height + 2

          Flickable {
            id: inspectorFlick
            anchors.fill: parent
            contentWidth: width
            contentHeight: inspectorStack.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            Item {
              id: inspectorStack
              width: inspectorFlick.width - (inspectorScrollContainer.hasOverflow ? Style.space(8) : 0)
              implicitHeight: host.inspectorTab === "overview" ? overviewCol.implicitHeight : configCol.implicitHeight

              // ---- SUB-TAB A: OVERVIEW ----------------------------
              ColumnLayout {
                id: overviewCol
                width: parent.width
                visible: host.inspectorTab === "overview"
                spacing: Style.space(10)

                PanelSectionHeader {
                  visible: host.selectedApp && !!host.selectedApp.update_available &&
                           host.selectedApp.update_source && !!host.selectedApp.update_source.available_notes
                  text: catalog.t("inspector.releaseNotes")
                  foreground: host.fg
                }

                Rectangle {
                  Layout.fillWidth: true
                  visible: host.selectedApp && !!host.selectedApp.update_available &&
                           host.selectedApp.update_source && !!host.selectedApp.update_source.available_notes
                  implicitHeight: Math.min(Style.space(180), notesText.implicitHeight + Style.space(16))
                  radius: Style.cornerRadius
                  color: host.subtleFill
                  border.width: 1
                  border.color: host.borderHairline
                  clip: true

                  Flickable {
                    anchors.fill: parent
                    anchors.margins: Style.space(8)
                    contentWidth: width
                    contentHeight: notesText.implicitHeight
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds

                    Text {
                      id: notesText
                      width: parent.width
                      wrapMode: Text.WordWrap
                      text: (host.selectedApp && host.selectedApp.update_source && host.selectedApp.update_source.available_notes)
                        ? String(host.selectedApp.update_source.available_notes)
                        : ""
                      textFormat: Text.PlainText
                      font.family: host.fontFam
                      font.pixelSize: Style.font.caption
                      color: host.fgDim
                    }
                  }
                }

                Rectangle {
                  Layout.fillWidth: true
                  visible: host.selectedApp && host.selectedApp.update_source && !!host.selectedApp.update_source.last_error
                  implicitHeight: errCardCol.implicitHeight + Style.space(14)
                  radius: Style.cornerRadius
                  color: Util.alpha(host.urgentCol, 0.12)
                  border.width: 1
                  border.color: Util.alpha(host.urgentCol, 0.42)

                  ColumnLayout {
                    id: errCardCol
                    anchors.fill: parent
                    anchors.margins: Style.space(7)
                    spacing: Style.space(5)

                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      text: "󰀪 " + catalog.t("inspector.updateError")
                      textFormat: Text.PlainText
                      font.family: host.fontFam
                      font.pixelSize: Style.font.caption
                      font.weight: Font.DemiBold
                      color: host.urgentCol
                    }

                    Text {
                      Layout.fillWidth: true
                      Layout.minimumWidth: 0
                      wrapMode: Text.WordWrap
                      text: (host.selectedApp && host.selectedApp.update_source && host.selectedApp.update_source.last_error)
                        ? String(host.selectedApp.update_source.last_error)
                        : ""
                      textFormat: Text.PlainText
                      font.family: host.fontFam
                      font.pixelSize: Style.font.caption
                      color: host.fg
                    }

                    RowLayout {
                      Layout.fillWidth: true
                      spacing: Style.space(6)
                      Button {
                        iconText: "󰔪"
                        iconSize: Style.font.caption
                        text: catalog.t("inspector.retryCheck")
                        fontSize: Style.font.caption
                        horizontalPadding: Style.space(8)
                        verticalPadding: Style.space(3)
                        bordered: true
                        onClicked: {
                          var svc = host.service ? host.service() : Store.service()
                          if (svc && host.selectedApp) svc.checkUpdates(host.selectedApp.id, false)
                        }
                      }
                      Button {
                        iconText: "󰒓"
                        iconSize: Style.font.caption
                        text: catalog.t("inspector.editSource")
                        fontSize: Style.font.caption
                        horizontalPadding: Style.space(8)
                        verticalPadding: Style.space(3)
                        bordered: true
                        onClicked: {
                          if (host.selectedApp) host.loadConfigFormFor(host.selectedApp)
                          host.inspectorTab = "config"
                        }
                      }
                      Item { Layout.fillWidth: true }
                    }
                  }
                }

                PanelSectionHeader {
                  text: catalog.t("inspector.actions")
                  foreground: host.fg
                }

                GridLayout {
                  Layout.fillWidth: true
                  columns: 2
                  columnSpacing: Style.space(6)
                  rowSpacing: Style.space(6)

                  Button {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: "󰐊"
                    iconSize: Style.font.caption
                    enabled: libraryPage.canLaunch
                    text: catalog.t("menu.newInstance")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    bordered: true
                    onClicked: {
                      var svc = host.service ? host.service() : Store.service()
                      if (svc && host.selectedApp) svc.launchApp(host.selectedApp.id, true)
                      host.dismissIfUnpinned()
                    }
                  }

                  // Desktop Actions parsed from [Desktop Action ...]
                  Repeater {
                    model: (host.selectedApp && host.selectedApp.actions) ? host.selectedApp.actions : []
                    delegate: Button {
                      required property var modelData
                      Layout.fillWidth: true
                      Layout.preferredWidth: 1
                      leftAlign: true
                      iconText: "󰐊"
                      iconSize: Style.font.caption
                      enabled: libraryPage.canLaunch
                      text: modelData.name || modelData.id
                      fontSize: Style.font.caption
                      horizontalPadding: Style.space(9)
                      verticalPadding: Style.space(5)
                      bordered: true
                      accent: host.accentCol
                      onClicked: {
                        var svc = host.service ? host.service() : Store.service()
                        if (svc && host.selectedApp) svc.launchAction(host.selectedApp.id, modelData.id)
                        host.dismissIfUnpinned()
                      }
                    }
                  }

                  Button {
                    visible: host.selectedApp && !!host.selectedApp.update_source
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: "󰔪"
                    iconSize: Style.font.caption
                    text: catalog.t("menu.checkUpdate")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    bordered: true
                    onClicked: {
                      var svc = host.service ? host.service() : Store.service()
                      if (svc && host.selectedApp) svc.checkUpdates(host.selectedApp.id, false)
                    }
                  }

                  Button {
                    visible: host.selectedReleaseUrl !== ""
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: "󰌹"
                    iconSize: Style.font.caption
                    text: catalog.t("menu.openRelease")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    bordered: true
                    onClicked: {
                      var svc = host.service ? host.service() : Store.service()
                      if (svc) svc.openUrl(host.selectedReleaseUrl)
                      host.dismissIfUnpinned()
                    }
                  }

                  Button {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: "󰉋"
                    iconSize: Style.font.caption
                    text: catalog.t("menu.openFolder")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    bordered: true
                    onClicked: {
                      var svc = host.service ? host.service() : Store.service()
                      if (svc && host.selectedApp) svc.openFolder(host.selectedApp.file_path)
                      host.dismissIfUnpinned()
                    }
                  }

                  Button {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: "󰝰"
                    iconSize: Style.font.caption
                    enabled: libraryPage.canLaunch
                    text: catalog.t("menu.extract")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    bordered: true
                    onClicked: {
                      var svc = host.service ? host.service() : Store.service()
                      if (svc && host.selectedApp) svc.extractApp(host.selectedApp.id, host.selectedApp.name)
                      host.dismissIfUnpinned()
                    }
                  }

                  Button {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: "󰆏"
                    iconSize: Style.font.caption
                    text: catalog.t("menu.copyCli")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    bordered: true
                    onClicked: {
                      var svc = host.service ? host.service() : Store.service()
                      if (svc && host.selectedApp) svc.copyToClipboard("capsule launch " + host.selectedApp.id, "CLI command")
                    }
                  }

                  Button {
                    visible: host.selectedApp && !!host.selectedApp.sha256
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: "󰆏"
                    iconSize: Style.font.caption
                    text: catalog.t("menu.copySha")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    bordered: true
                    onClicked: {
                      var svc = host.service ? host.service() : Store.service()
                      if (svc && host.selectedApp) svc.copyToClipboard(host.selectedApp.sha256, "SHA-256")
                    }
                  }

                  Button {
                    visible: host.selectedApp && !!host.selectedApp.can_rollback && !host.selectedJob
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: "󰕌"
                    iconSize: Style.font.caption
                    text: catalog.t("menu.rollback")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    bordered: true
                    onClicked: {
                      var svc = host.service ? host.service() : Store.service()
                      if (svc && host.selectedApp) svc.rollbackApp(host.selectedApp.id, host.selectedApp.name)
                    }
                  }

                  Button {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: (host.selectedApp && host.selectedApp.hidden) ? "󰈈" : "󰈉"
                    iconSize: Style.font.caption
                    text: (host.selectedApp && host.selectedApp.hidden) ? catalog.t("menu.unhide") : catalog.t("menu.hide")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    bordered: true
                    onClicked: {
                      var svc = host.service ? host.service() : Store.service()
                      if (svc && host.selectedApp) {
                        svc.setHidden(host.selectedApp.id, host.selectedApp.name, !host.selectedApp.hidden)
                      }
                    }
                  }
                }

                PanelSectionHeader {
                  text: catalog.t("inspector.details")
                  foreground: host.fg
                }

                Rectangle {
                  Layout.fillWidth: true
                  implicitHeight: detailsCol.implicitHeight + Style.space(16)
                  radius: Style.cornerRadius
                  color: host.subtleFill
                  border.width: 1
                  border.color: host.borderHairline

                  ColumnLayout {
                    id: detailsCol
                    anchors.fill: parent
                    anchors.margins: Style.space(8)
                    spacing: Style.space(6)

                    RowLayout {
                      Layout.fillWidth: true
                      spacing: Style.space(8)
                      Text {
                        text: catalog.t("inspector.sourceLabel")
                        textFormat: Text.PlainText
                        font.family: host.fontFam
                        font.pixelSize: Style.font.caption
                        color: host.fgDim
                      }
                      Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        horizontalAlignment: Text.AlignRight
                        elide: Text.ElideRight
                        text: {
                          if (!host.selectedApp || !host.selectedApp.update_source) return catalog.t("inspector.noSource")
                          var s = host.selectedApp.update_source
                          return (s.kind || "") + ":" + (s.repo || s.url || "")
                        }
                        textFormat: Text.PlainText
                        font.family: host.fontFam
                        font.pixelSize: Style.font.caption
                        color: (host.selectedApp && host.selectedApp.update_source) ? host.accentCol : host.fgFaint
                      }
                    }

                    RowLayout {
                      Layout.fillWidth: true
                      spacing: Style.space(8)
                      Text {
                        text: catalog.t("inspector.launchLabel")
                        textFormat: Text.PlainText
                        font.family: host.fontFam
                        font.pixelSize: Style.font.caption
                        color: host.fgDim
                      }
                      Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        horizontalAlignment: Text.AlignRight
                        elide: Text.ElideRight
                        text: host.launchProfileSummary(host.selectedApp)
                        textFormat: Text.PlainText
                        font.family: host.fontFam
                        font.pixelSize: Style.font.caption
                        color: host.fg
                      }
                    }

                    RowLayout {
                      Layout.fillWidth: true
                      spacing: Style.space(8)
                      visible: host.selectedApp && (host.selectedApp.launch_count || 0) > 0
                      Text {
                        text: catalog.t("inspector.usageLabel")
                        textFormat: Text.PlainText
                        font.family: host.fontFam
                        font.pixelSize: Style.font.caption
                        color: host.fgDim
                      }
                      Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        horizontalAlignment: Text.AlignRight
                        elide: Text.ElideRight
                        text: {
                          if (!host.selectedApp) return ""
                          var c = catalog.t("inspector.launches").arg(String(host.selectedApp.launch_count || 0))
                          var rel = Store.formatRelativeTime(host.selectedApp.last_launched_at)
                          return rel ? (c + " · " + rel) : c
                        }
                        textFormat: Text.PlainText
                        font.family: host.fontFam
                        font.pixelSize: Style.font.caption
                        color: host.fgDim
                      }
                    }

                    RowLayout {
                      Layout.fillWidth: true
                      spacing: Style.space(8)
                      Text {
                        text: catalog.t("inspector.fileLabel")
                        textFormat: Text.PlainText
                        font.family: host.fontFam
                        font.pixelSize: Style.font.caption
                        color: host.fgDim
                      }
                      Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        horizontalAlignment: Text.AlignRight
                        elide: Text.ElideMiddle
                        text: host.selectedApp ? host.shortPath(host.selectedApp.file_path) : ""
                        textFormat: Text.PlainText
                        font.family: host.fontFam
                        font.pixelSize: Style.font.caption
                        color: host.fgDim
                      }
                    }
                  }
                }

                PanelSectionHeader {
                  text: catalog.t("inspector.danger")
                  foreground: host.fg
                }

                GridLayout {
                  Layout.fillWidth: true
                  columns: 2
                  columnSpacing: Style.space(6)
                  rowSpacing: Style.space(6)

                  Button {
                    readonly property bool armed: host.selectedApp && host.confirmRemoveId === host.selectedApp.id
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: armed ? "󰄬" : "󰆴"
                    iconSize: Style.font.caption
                    text: armed ? catalog.t("menu.confirmRemove") : catalog.t("menu.remove")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    foreground: host.urgentCol
                    accent: host.urgentCol
                    bordered: true
                    selected: armed
                    onClicked: {
                      if (!host.selectedApp) return
                      if (!armed) {
                        host.confirmRemoveId = host.selectedApp.id
                        host.armRemoval()
                      } else {
                        host.confirmRemoveId = ""
                        if (host.removeApp) {
                          host.removeApp(host.selectedApp.id, host.selectedApp.name, true, null)
                        } else {
                          var svc = host.service ? host.service() : Store.service()
                          if (svc) svc.removeApp(host.selectedApp.id, host.selectedApp.name, true, null)
                        }
                      }
                    }
                  }

                  Button {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    leftAlign: true
                    iconText: "󰆴"
                    iconSize: Style.font.caption
                    text: catalog.t("menu.removeClean")
                    fontSize: Style.font.caption
                    horizontalPadding: Style.space(9)
                    verticalPadding: Style.space(5)
                    foreground: host.urgentCol
                    accent: host.urgentCol
                    bordered: true
                    onClicked: host.reviewCleanup(host.selectedApp)
                  }
                }
              }

              // ---- SUB-TAB B: PER-APP CONFIGURE -------------------
              AppEditor {
                id: configCol
                host: libraryPage.host
                catalog: libraryPage.catalog
              }
            }
          }

          EdgeMist {
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            height: Style.space(20)
            edge: "bottom"
            tint: Commons.Color.popups.background
            visible: inspectorScrollContainer.hasOverflow && (inspectorFlick.contentY + inspectorFlick.height) < (inspectorFlick.contentHeight - 2)
          }

          Rectangle {
            visible: inspectorScrollContainer.hasOverflow
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.right: parent.right
            width: Style.space(3)
            radius: width / 2
            color: Util.alpha(host.fg, 0.08)

            Rectangle {
              width: parent.width
              radius: width / 2
              color: Util.alpha(host.accentCol, 0.55)
              y: inspectorFlick.contentHeight > 0
                ? Math.max(0, Math.min(parent.height - height, (inspectorFlick.contentY / inspectorFlick.contentHeight) * parent.height))
                : 0
              height: inspectorFlick.contentHeight > 0
                ? Math.max(Style.space(24), (inspectorFlick.height / inspectorFlick.contentHeight) * parent.height)
                : parent.height
            }
          }
        }
      }
    }
  }
}
