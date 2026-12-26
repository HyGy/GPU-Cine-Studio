import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// The transcriptions since the program was started (TranscriptStore.jobs): the
// running one with its GPU, those that wait, and what became of the others.
Rectangle {
    id: page
    color: palette.window
    border.color: "#1d1d1d"
    border.width: 1
    readonly property var store: root.transcripts
    property bool hasUnseen: false
    function markSeen() { hasUnseen = false }
    Connections { target: page.store; function onJobEnded() { page.hasUnseen = true } }

    function took(ms) { var s = Math.max(0, Math.round(ms / 1000)); return Math.floor(s / 60) + ":" + (s % 60 < 10 ? "0" : "") + s % 60 }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 15
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            Button {
                objectName: "transcribeAllButton"
                readonly property int count: { page.store.revision; return page.visible && editingWorkspaceLoader.item ? editingWorkspaceLoader.item.filesWithoutText().length : 0 }
                text: count > 0 ? "Transcribe All Files of the Project Bin (" + count + ")" : "Every file with sound has a transcript"
                enabled: count > 0
                Layout.preferredHeight: 28
                onClicked: editingWorkspaceLoader.item.transcribeAll()
            }
            Item { Layout.fillWidth: true }
            Button {
                objectName: "transcriptJobsStop"
                visible: page.store.running !== "" || page.store.queue.length > 0
                text: "Stop All"
                Layout.preferredHeight: 28
                onClicked: page.store.stopAll()
            }
            Button {
                visible: page.store.jobs.count > 0
                text: "Clear Finished"
                Layout.preferredHeight: 28
                onClicked: page.store.clearJobs()
            }
        }
        Label {
            visible: page.store.jobs.count === 0
            text: "No transcripts were made since the program was started."
            color: "#aaaaaa"
            font.pixelSize: 14
            Layout.fillWidth: true
            Layout.fillHeight: true
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        ListView {
            id: list
            objectName: "transcriptJobsList"
            visible: count > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: 8
            model: page.store.jobs
            ScrollBar.vertical: ScrollBar { id: bar }
            delegate: Rectangle {
                id: row
                required property var model
                readonly property bool working: model.state === "working"
                width: list.width - (bar.visible ? bar.width : 0)
                height: rows.implicitHeight + 20
                radius: 4
                color: "#232629"
                border.color: working ? "#3daee9" : model.state === "done" ? "#27ae60" : model.state === "failed" ? "#c0392b" : "#444"
                ColumnLayout {
                    id: rows
                    anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
                    spacing: 5
                    RowLayout {
                        spacing: 10
                        Text { text: row.model.name; color: "#eff0f1"; font.bold: true; font.pixelSize: 15; elide: Text.ElideMiddle; Layout.fillWidth: true }
                        Text {
                            objectName: "transcriptJobState_" + row.model.index
                            text: row.working ? page.store.stage : { waiting: "Waiting", done: "Finished", failed: "Failed", stopped: "Stopped" }[row.model.state] || ""
                            color: row.working ? "#3daee9" : row.model.state === "waiting" ? "#f39c12" : row.model.state === "done" ? "#27ae60" : "#e0a0a0"
                            font.bold: true; font.pixelSize: 13
                        }
                        Button {
                            visible: row.working || row.model.state === "waiting"
                            text: "Stop"
                            Layout.preferredHeight: 24
                            onClicked: page.store.stopJob(row.model.file, row.working)
                        }
                    }
                    Text {
                        objectName: "transcriptJobInfo_" + row.model.index
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        color: "#aaaaaa"
                        font.pixelSize: 12
                        text: row.model.what + (row.model.device !== "" ? "  \u00b7  on " + row.model.device : "")
                              + (row.model.end > 0 ? "  \u00b7  took " + page.took(row.model.end - row.model.start) : "")
                    }
                    ProgressBar { visible: row.working; Layout.fillWidth: true; implicitHeight: 6; value: page.store.progress; indeterminate: visible && value === 0 }
                    Text { visible: text !== ""; Layout.fillWidth: true; wrapMode: Text.Wrap; color: "#e0b060"; font.pixelSize: 12; text: row.model.note }
                }
            }
        }
    }
}
