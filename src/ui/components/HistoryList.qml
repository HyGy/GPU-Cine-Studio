import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// The rows of the undo history: time, operation, (timeline,) who made it.
// Used by the History window (HistoryWindow.qml) and the History tab of
// Project Settings.
//   rows: [{pos, label, ts, source, clientName, undone, current, timeline}],
//   in the order to show them. ts 0 = the "start" row.
Rectangle {
    id: list
    property var rows: []
    property bool showTimeline: false
    property bool selectable: false
    property int selectedPos: -1          // pos of the picked row, -1 none
    property string emptyText: "No operations yet."

    color: "#232629"
    border.color: "#5d6066"
    radius: 3
    clip: true

    function timeText(ts) { return ts > 0 ? Qt.formatDateTime(new Date(ts), "yyyy-MM-dd  HH:mm:ss") : "" }

    component Cell: Label {
        property bool dim: false
        color: dim ? "#7a7c7f" : "#eff0f1"
        font.pixelSize: 12
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
        Layout.fillHeight: true
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 1
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: false
            Layout.preferredHeight: 26
            Layout.leftMargin: 26
            Layout.rightMargin: 10
            spacing: 10
            Cell { text: "Time"; dim: true; Layout.preferredWidth: 140 }
            Cell { text: "Operation"; dim: true; Layout.fillWidth: true }
            Cell { visible: list.showTimeline; text: "Timeline"; dim: true; Layout.preferredWidth: 130 }
            Cell { text: "By"; dim: true; Layout.preferredWidth: 90 }
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: "#5d6066" }

        ListView {
            id: view
            objectName: "historyRows"
            Layout.fillWidth: true
            Layout.fillHeight: true
            model: list.rows
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: view.contentHeight > view.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }

            delegate: Rectangle {
                id: row
                required property var modelData
                required property int index
                readonly property bool picked: list.selectable && modelData.pos === list.selectedPos
                width: view.width
                height: 26
                color: picked ? "#2f5d80" : (area.containsMouse && list.selectable ? "#3a3f44" : (index % 2 ? "#272a2e" : "transparent"))

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 10
                    spacing: 10
                    Text {
                        Layout.preferredWidth: 8
                        text: row.modelData.current ? "\u25b8" : ""
                        color: "#3daee9"
                        font.pixelSize: 12
                    }
                    Cell { text: list.timeText(row.modelData.ts); dim: row.modelData.undone; Layout.preferredWidth: 140 }
                    Cell {
                        text: row.modelData.label + (row.modelData.undone ? "   (undone)" : "")
                        dim: row.modelData.undone
                        font.bold: row.modelData.current
                        Layout.fillWidth: true
                    }
                    Cell { visible: list.showTimeline; text: row.modelData.timeline || ""; dim: row.modelData.undone; Layout.preferredWidth: 130 }
                    Cell {
                        text: row.modelData.ts > 0 ? (row.modelData.source === "ai" ? (row.modelData.clientName || "AI") : "You") : ""
                        dim: true
                        Layout.preferredWidth: 90
                    }
                }
                MouseArea {
                    id: area
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: list.selectable
                    onClicked: list.selectedPos = row.modelData.pos
                }
            }

            Label {
                anchors.centerIn: parent
                visible: view.count === 0
                text: list.emptyText
                color: "#aaaaaa"
                font.pixelSize: 12
            }
        }
    }
}
