import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0

// File > Import Timeline...: the timelines of a file, or of another project (which
// is only read), added to the open project.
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
                objectName: "timelineRow" + index
                width: ListView.view.width
                text: modelData.name + "  (" + modelData.clips + (modelData.clips === 1 ? " clip)" : " clips)")
                checked: dlg.chosen.indexOf(modelData.id) >= 0
                onToggled: {
                    dlg.choose(modelData.id, checked)
                    checked = Qt.binding(function() { return dlg.chosen.indexOf(modelData.id) >= 0 })
                }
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
    signal accepted(var list, string fileName)          // other programs' files
    signal acceptedFile(string fileJson, var keys)       // our own

    // The chosen ones (keys) and every timeline inside them.
    function withInner(all, keys) {
        var need = new Set(keys)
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
    // Names of those that come along without being chosen.
    readonly property var comeAlong: {
        if (!found.ok || !chosen.length) return []
        return withInner(JSON.parse(found.timelines), chosen).filter(function(t) { return chosen.indexOf(t.key) < 0 })
                                                             .map(function(t) { return "\"" + t.name + "\"" })
    }
    function pick() { fileDialog.open() }
    function load(path) {
        error = ""
        // <name>.fcpxmld is a folder with Info.fcpxml in it: its name counts
        fileName = path.replace(/\.fcpxmld\/Info\.fcpxml$/i, ".fcpxmld").replace(/\/+$/, "").replace(/^.*\//, "").replace(/\.[a-z]+$/i, "")
        chosen = []
        found = Backend.readTimelines(path)
        rows = found.ok ? found.rows.filter(function(r) { return !r.inner })
                                    .map(function(r, i) { return { id: r.key, name: r.name || ("Timeline " + (i + 1)), clips: r.clips } }) : []
        chosen = rows.map(function(r) { return r.id })
        if (!found.ok) error = found.error
        open()
    }

    function doImport() {
        if (found.file) { acceptedFile(found.file, chosen); return }
        accepted(withInner(JSON.parse(found.timelines), chosen), fileName)
    }

    FileDialog {
        id: fileDialog
        title: "Import Timeline"
        fileMode: FileDialog.OpenFile
        nameFilters: ["Timelines and projects (*.gpucst *.gpucs *.otio *.fcpxml)", "GPU Cine Studio timelines (*.gpucst)",
                      "GPU Cine Studio projects (*.gpucs)", "OpenTimelineIO (*.otio)", "Final Cut Pro XML (*.fcpxml)"]
        onAccepted: dlg.load(decodeURIComponent(selectedFile.toString().replace("file://", "")))
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        Info { visible: !!dlg.found.ok; text: "The timelines of \"" + dlg.fileName + "\" are added to this project; no timeline in it changes." }
        CheckBox {
            objectName: "allTimelines"
            text: "All timelines"
            visible: dlg.rows.length > 1
            checked: dlg.chosen.length === dlg.rows.length
            onClicked: {
                dlg.chosen = checked ? dlg.rows.map(function(r) { return r.id }) : []
                checked = Qt.binding(function() { return dlg.chosen.length === dlg.rows.length })
            }
        }
        TimelineList { model: dlg.rows }
        Info {
            objectName: "comeAlong"
            visible: dlg.comeAlong.length > 0
            text: "Used inside them, so also imported: " + dlg.comeAlong.join(", ")
        }
        Info {
            objectName: "importMissing"
            visible: !!dlg.found.ok && dlg.found.missing.length > 0
            color: "#e5c07b"
            text: visible ? dlg.found.missing.length + " of " + dlg.found.media.length
                            + " media files are not found; File > Missing Media... can locate them after the import." : ""
        }
        Info {
            objectName: "importNotes"
            visible: !!dlg.found.ok && dlg.found.notes.length > 0
            text: visible ? "\u2022 " + dlg.found.notes.join("\n\u2022 ") : ""
        }
        Info { visible: dlg.error !== ""; color: "#ff7b72"; text: dlg.error }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button { text: "Cancel"; onClicked: dlg.close() }
            Button {
                objectName: "importButton"
                text: "Import"
                enabled: dlg.chosen.length > 0
                onClicked: dlg.doImport()
            }
        }
    }
}
