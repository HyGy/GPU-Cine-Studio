import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0
import "components"

// Edit > History...: the active timeline's operations, newest first. The
// button takes the timeline to the picked version (that many undo / redo
// steps in one go); the steps after it stay as redo steps until a new edit.
Window {
    id: historyWindow
    title: "History" + (timelineName !== "" ? " \u2013 " + timelineName : "")
    width: 820
    height: 520
    minimumWidth: 700
    minimumHeight: 300
    flags: Qt.Dialog
    color: "#31363b"

    property var panel: null               // TimelinePanel
    property string timelineName: ""
    property bool editable: false          // a workspace with the timeline is shown

    readonly property var history: panel ? panel.undoHistory : null
    // pos = how many steps are done in that version; 0 = the start
    readonly property var rows: {
        if (!history || !visible) return []
        history.revision
        var e = history.entriesOf("")
        var done = history.undoCount
        var out = [{ pos: 0, label: "Start of the history", ts: 0, source: "", clientName: "", undone: false, current: done === 0 }]
        for (var i = 0; i < e.length; i++)
            out.push(Object.assign({}, e[i], { pos: i + 1, current: i + 1 === done }))
        return out.reverse()
    }
    onVisibleChanged: if (!visible) filter.clear()

    function restoreSelected() {
        if (!restoreButton.enabled) return
        panel.stepHistory(list.selectedPos - history.undoCount)
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: historyWindow.visible
        onActivated: historyWindow.close()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 10

        HistoryFilter {
            id: filter
            objectName: "historyFilter"
            Layout.fillWidth: true
            allRows: historyWindow.rows
            onRowsChanged: list.selectedPos = -1       // never restore a row that is not shown
        }
        HistoryList {
            id: list
            objectName: "historyList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            selectable: true
            rows: filter.rows
            emptyText: filter.filtered ? "No operation matches the filter." : "No operations yet."
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            Label {
                Layout.fillWidth: true
                elide: Text.ElideRight
                color: "#aaaaaa"
                font.pixelSize: 11
                text: !historyWindow.editable ? "Switch to Editing, Effects or Colour to restore a version."
                      : filter.filtered ? filter.countText : "\u25b8 marks the current version."
            }
            Button {
                id: restoreButton
                objectName: "historyRestore"
                text: "Restore This Version"
                highlighted: enabled
                enabled: historyWindow.editable && !!historyWindow.history && !historyWindow.panel.undoBusy
                         && list.selectedPos >= 0 && list.selectedPos !== historyWindow.history.undoCount
                onClicked: historyWindow.restoreSelected()
            }
            Button { text: "Close"; onClicked: historyWindow.close() }
        }
    }
}
