import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0

// A timeline of another project, linked into the open one: it is only read, and
// follows its project (TimelineStore.addLink()). With linkId it is "Locate...":
// the same clips get their timeline from the chosen file.
Window {
    id: dlg
    objectName: "linkTimelineDialog"
    title: (linkId === "" ? "Link Timeline" : "Locate Linked Timeline") + " — GPU Cine Studio"
    width: 520
    height: 420
    minimumWidth: 420
    minimumHeight: 300
    visible: false
    modality: Qt.ApplicationModal
    flags: Qt.Dialog
    color: "#31363b"

    property var store: null
    property string linkId: ""
    property string error: ""
    property string file: ""
    property var project: ({})      // Backend.readProjectTimelines()
    property var rows: []           // [{id, name, clips}]
    property string chosen: ""
    signal done(string id)

    function pick(id) {
        linkId = id || ""
        fileDialog.open()
    }
    function load(path) {
        error = ""
        rows = []
        chosen = ""
        file = path
        project = Backend.readProjectTimelines(path)
        if (!project.ok) error = project.error
        else if (project.path === store.projectFile()) error = "This is the open project: its own timelines are in the Timelines tab already."
        else {
            rows = JSON.parse(project.timelines).items.map(function(t) {
                return { id: String(t.id), name: t.name || "", clips: ((t.state || {}).clips || []).length }
            })
            var l = store.links.get(linkId)
            var same = l ? rows.filter(function(r) { return r.id === l.timelineId }) : []
            chosen = same.length > 0 ? same[0].id : rows.length > 0 ? rows[0].id : ""
        }
        x = Screen.virtualX + (Screen.width - width) / 2
        y = Screen.virtualY + (Screen.height - height) / 2
        show()
        raise()
    }
    function accept() {
        var r = linkId === "" ? store.addLink(project.path, chosen) : store.relocateLink(linkId, project.path, chosen)
        if (!r.ok) { error = r.message; return }
        close()
        done(r.id)
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: dlg.visible
        onActivated: dlg.close()
    }

    FileDialog {
        id: fileDialog
        title: dlg.linkId === "" ? "Link a Timeline of Another Project" : "Locate the Project"
        fileMode: FileDialog.OpenFile
        nameFilters: ["GPU Cine Studio projects (*.gpucs)"]
        onAccepted: dlg.load(decodeURIComponent(selectedFile.toString().replace("file://", "")))
    }

    component Info: Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: "#a0a4a8"
        font.pixelSize: 12
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        Info {
            visible: !!dlg.project.ok
            text: "Timelines of \"" + (dlg.project.name || "") + "\". The chosen one can be placed as a clip here; it is changed only in its own project."
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: "#232629"
            border.color: "#4d5057"
            ListView {
                anchors.fill: parent
                anchors.margins: 4
                clip: true
                model: dlg.rows
                ScrollBar.vertical: ScrollBar {}
                delegate: RadioButton {
                    required property var modelData
                    required property int index
                    objectName: "linkRow" + index
                    width: ListView.view.width
                    text: modelData.name + "  (" + modelData.clips + (modelData.clips === 1 ? " clip)" : " clips)")
                    checked: dlg.chosen === modelData.id
                    onClicked: { dlg.error = ""; dlg.chosen = modelData.id }
                }
            }
        }
        Info { objectName: "linkError"; visible: dlg.error !== ""; color: "#ff7b72"; text: dlg.error }
        RowLayout {
            Layout.fillWidth: true
            Button { text: "Other Project..."; onClicked: fileDialog.open() }
            Item { Layout.fillWidth: true }
            Button { text: "Cancel"; onClicked: dlg.close() }
            Button {
                objectName: "linkButton"
                text: dlg.linkId === "" ? "Link" : "Use This"
                enabled: dlg.chosen !== ""
                onClicked: dlg.accept()
            }
        }
    }
}
