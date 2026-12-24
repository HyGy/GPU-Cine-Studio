import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0

// File > Import Timeline (OTIO)...: the timelines of a file, added to the open project.
Window {
    id: dlg
    title: "Import Timeline — GPU Cine Studio"
    width: 560
    height: 460
    minimumWidth: 440
    minimumHeight: 320
    visible: false
    modality: Qt.ApplicationModal
    flags: Qt.Dialog
    color: "#31363b"

    property string error: ""
    function showError(text) { error = text }
    function open() {
        x = Screen.virtualX + (Screen.width - width) / 2
        y = Screen.virtualY + (Screen.height - height) / 2
        show()
        raise()
    }

    // Esc = the Cancel button
    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: dlg.visible
        onActivated: dlg.close()
    }

    component Info: Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: "#a0a4a8"
        font.pixelSize: 12
    }
    component TimelineList: Rectangle {
        property alias model: list.model
        Layout.fillWidth: true
        Layout.fillHeight: true
        color: "#232629"
        border.color: "#4d5057"
        ListView {
            id: list
            anchors.fill: parent
            anchors.margins: 4
            clip: true
            ScrollBar.vertical: ScrollBar {}
            delegate: CheckBox {
                required property var modelData
                required property int index
                objectName: "otioRow" + index
                width: ListView.view.width
                text: modelData.name + "  (" + modelData.clips + (modelData.clips === 1 ? " clip)" : " clips)")
                checked: dlg.chosen.indexOf(modelData.id) >= 0
                onToggled: dlg.choose(modelData.id, checked)
            }
        }
    }

    property var chosen: []
    function choose(id, on) {
        var c = chosen.filter(function(x) { return x !== id })
        if (on) c.push(id)
        chosen = c
    }

    property string fileName: ""
    property var found: ({})
    property var rows: []
    signal accepted(var list, string fileName)

    // The chosen ones and every timeline inside them.
    function withInner(all, ids) {
        var need = new Set(ids.map(function(i) { return all[i].key }))
        for (var grew = true; grew;) {
            grew = false
            all.forEach(function(t) {
                if (need.has(t.key)) (t.state.clips || []).forEach(function(c) {
                    if (c.timelineRef && !need.has(c.timelineRef)) { need.add(c.timelineRef); grew = true }
                })
            })
        }
        return all.filter(function(t) { return need.has(t.key) })
    }
    function pick() { fileDialog.open() }
    function load(path) {
        error = ""
        fileName = path.substring(path.lastIndexOf("/") + 1).replace(/\.otio$/i, "")
        found = Backend.readOtio(path)
        rows = found.ok ? found.names.map(function(n, i) { return { id: i, name: n || ("Timeline " + (i + 1)), clips: found.clipCounts[i] } }) : []
        chosen = rows.map(function(r) { return r.id })
        if (!found.ok) error = found.error
        open()
    }

    FileDialog {
        id: fileDialog
        title: "Import Timeline"
        fileMode: FileDialog.OpenFile
        nameFilters: ["OpenTimelineIO (*.otio)"]
        onAccepted: dlg.load(decodeURIComponent(selectedFile.toString().replace("file://", "")))
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        Info { text: "The timelines of \"" + dlg.fileName + "\" are added to this project; nothing in it changes." }
        TimelineList { model: dlg.rows }
        Info {
            objectName: "otioMissing"
            visible: !!dlg.found.ok && dlg.found.missing.length > 0
            color: "#e5c07b"
            text: visible ? dlg.found.missing.length + " of " + dlg.found.media.length
                            + " media files are not found; File > Missing Media... can locate them after the import." : ""
        }
        Info {
            objectName: "otioNotes"
            visible: !!dlg.found.ok && dlg.found.notes.length > 0
            text: visible ? "\u2022 " + dlg.found.notes.join("\n\u2022 ") : ""
        }
        Info { visible: dlg.error !== ""; color: "#ff7b72"; text: dlg.error }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button { text: "Cancel"; onClicked: dlg.close() }
            Button {
                objectName: "otioImport"
                text: "Import"
                enabled: dlg.chosen.length > 0
                onClicked: {
                    var all = JSON.parse(dlg.found.timelines)
                    dlg.accepted(dlg.withInner(all, dlg.chosen), dlg.fileName)
                }
            }
        }
    }
}
