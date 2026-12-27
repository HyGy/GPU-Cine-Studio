import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0

// Help > Report a Problem..., and at the start after the program ended unexpectedly.
// It makes one .zip; the user looks at it, saves it and sends it.
Window {
    id: dlg
    width: 640
    height: 640
    minimumWidth: 520
    minimumHeight: 480
    visible: false
    flags: Qt.Dialog
    color: "#31363b"
    title: "Report a Problem — GPU Cine Studio"

    property string projectFile: ""      // the saved project that may go with it
    property string stopped: ""          // ProblemReport.lastStop when shown because of it
    property var files: []               // ProblemReport.contents()
    property var left: ({})              // names of files not to be sent
    property int shown: -1               // the file whose text is shown
    property string savedPath: ""
    property string error: ""

    function present(afterStop) {
        stopped = afterStop ? ProblemReport.lastStop : ""
        description.text = ""
        withProject.checked = false
        left = {}
        shown = -1
        savedPath = ""
        error = ""
        files = ProblemReport.contents("")
        x = Screen.virtualX + (Screen.width - width) / 2
        y = Screen.virtualY + (Screen.height - height) / 2
        show()
        raise()
    }
    function setSent(name, on) {
        var l = Object.assign({}, left)
        l[name] = !on
        left = l
        savedPath = ""
    }
    function saveTo(path) {
        error = ProblemReport.save(path, files.filter(function(f) { return !left[f.name] }), description.text)
        savedPath = error === "" ? path : ""
        return error === ""
    }
    function sizeText(bytes) {
        return bytes < 1024 ? bytes + " B" : bytes < 1048576 ? Math.round(bytes / 1024) + " KB" : (bytes / 1048576).toFixed(1) + " MB"
    }

    // Esc = back from a file's text, then the Close button
    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: dlg.visible
        onActivated: if (dlg.shown >= 0) dlg.shown = -1; else dlg.close()
    }

    FileDialog {
        id: saveDialog
        title: "Save Report"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "zip"
        nameFilters: ["Zip file (*.zip)"]
        onAccepted: dlg.saveTo(decodeURIComponent(selectedFile.toString().replace("file://", "")))
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        Label {
            objectName: "reportHeadline"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: "#eff0f1"
            font.pixelSize: 15
            font.bold: true
            text: dlg.stopped === "freeze" ? "GPU Cine Studio stopped responding the last time."
                : dlg.stopped !== "" ? "GPU Cine Studio closed unexpectedly the last time."
                : "Report a problem"
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: "#a0a4a8"
            font.pixelSize: 12
            text: "Save the report as one .zip file, then add it to a new issue on GitHub. That page is public. "
                + "The program sends nothing by itself. Your user name, home folder, keys, passwords and e-mail addresses are taken out, "
                + "but names of media files and projects can be in it. Click a file to see what is in it."
        }

        Label { text: "What were you doing when it happened?"; color: "#eff0f1"; font.pixelSize: 12 }
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 80
            TextArea {
                id: description
                objectName: "reportDescription"
                wrapMode: TextEdit.Wrap
                textFormat: TextEdit.PlainText
                font.pixelSize: 12
                Accessible.name: "What were you doing when it happened?"
                background: Rectangle { color: "#232629"; border.color: description.activeFocus ? "#3daee9" : "#5d6066" }
                onTextChanged: dlg.savedPath = ""
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: "#232629"
            border.color: "#5d6066"

            ListView {
                objectName: "reportFiles"
                anchors.fill: parent
                anchors.margins: 1
                visible: dlg.shown < 0
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: dlg.files
                ScrollBar.vertical: ScrollBar {}
                delegate: Rectangle {
                    id: row
                    required property var modelData
                    required property int index
                    width: ListView.view.width
                    height: 40
                    color: rowMouse.containsMouse ? "#2f3439" : "transparent"

                    MouseArea {
                        id: rowMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: dlg.shown = row.index
                    }
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 14
                        spacing: 6
                        CheckBox {
                            checked: !dlg.left[row.modelData.name]
                            Accessible.name: "Put " + row.modelData.name + " into the report"
                            onToggled: dlg.setSent(row.modelData.name, checked)
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 0
                            Label { Layout.fillWidth: true; elide: Text.ElideRight; text: row.modelData.about; color: "#eff0f1"; font.pixelSize: 12 }
                            Label { Layout.fillWidth: true; elide: Text.ElideMiddle; text: row.modelData.name; color: "#a0a4a8"; font.pixelSize: 11 }
                        }
                        Label { text: dlg.sizeText(row.modelData.bytes); color: "#a0a4a8"; font.pixelSize: 11 }
                    }
                }
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 6
                visible: dlg.shown >= 0
                RowLayout {
                    Layout.fillWidth: true
                    Button { objectName: "reportBack"; text: "Back"; onClicked: dlg.shown = -1 }
                    Label {
                        Layout.fillWidth: true
                        elide: Text.ElideMiddle
                        color: "#eff0f1"
                        font.pixelSize: 12
                        text: dlg.shown >= 0 && dlg.shown < dlg.files.length ? dlg.files[dlg.shown].name : ""
                    }
                }
                // (a list of lines: a text of megabytes in one item would stop the window)
                ListView {
                    objectName: "reportText"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    model: dlg.shown >= 0 && dlg.shown < dlg.files.length ? dlg.files[dlg.shown].text.split("\n") : []
                    ScrollBar.vertical: ScrollBar {}
                    delegate: Text {
                        required property string modelData
                        width: ListView.view.width - 14
                        wrapMode: Text.WrapAnywhere
                        textFormat: Text.PlainText
                        color: "#c8ccd0"
                        font.pixelSize: 11
                        font.family: "Monospace"
                        text: modelData
                    }
                }
            }
        }

        CheckBox {
            id: withProject
            objectName: "reportWithProject"
            enabled: dlg.projectFile !== ""
            text: "Add the open project, as last saved (names, cuts and texts, no media files)"
            font.pixelSize: 12
            onToggled: { dlg.shown = -1; dlg.savedPath = ""; dlg.files = ProblemReport.contents(checked ? dlg.projectFile : "") }
        }

        Label {
            objectName: "reportResult"
            Layout.fillWidth: true
            visible: text !== ""
            wrapMode: Text.WrapAnywhere
            color: dlg.error !== "" ? "#e06060" : "#7fc97f"
            font.pixelSize: 12
            text: dlg.error !== "" ? "Could not save the report: " + dlg.error : dlg.savedPath !== "" ? "Saved: " + dlg.savedPath : ""
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Button {
                objectName: "reportSave"
                text: "Save Report..."
                highlighted: dlg.savedPath === ""
                onClicked: {
                    var url = "file://" + ProblemReport.defaultPath().split("/").map(encodeURIComponent).join("/")
                    saveDialog.currentFolder = url.slice(0, url.lastIndexOf("/"))
                    saveDialog.selectedFile = url
                    saveDialog.open()
                }
            }
            Button {
                objectName: "reportShow"
                text: "Show in Folder"
                enabled: dlg.savedPath !== ""
                onClicked: Qt.openUrlExternally("file://" + dlg.savedPath.slice(0, dlg.savedPath.lastIndexOf("/")).split("/").map(encodeURIComponent).join("/"))
            }
            Button {
                objectName: "reportOpenPage"
                text: "Open GitHub Page"
                highlighted: dlg.savedPath !== ""
                onClicked: Qt.openUrlExternally(ProblemReport.issuePage)
            }
            Item { Layout.fillWidth: true }
            Button { objectName: "reportClose"; text: "Close"; onClicked: dlg.close() }
        }
    }
}
