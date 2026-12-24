import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0

// File > Export Timeline (OTIO)...: which timelines, one file or one each, and
// what other programs will not show.
Window {
    id: dlg
    title: "Export Timeline — GPU Cine Studio"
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

    property var store: null
    property var rows: []
    property var notes: []
    property bool oneEach: false

    function present() {
        error = ""
        rows = store.listItems().map(function(t) { return { id: t.id, name: t.name, clips: t.clipCount } })
        chosen = [store.activeId]
        open()
    }
    onChosenChanged: {
        error = ""
        notes = visible || chosen.length ? run("", chosen).notes || [] : []
    }

    function run(path, ids) {
        if (!store || !ids.length) return { ok: false, error: "No timeline is chosen.", notes: [] }
        var d = store.otioData(ids)
        return Backend.exportOtio(path, d.timelines, d.media, String(Backend.getSetting("project/name", "")))
    }
    function fileNameOf(name) { return Backend.sanitizeFolderName(name) || "Timeline" }

    // target: the file, or the folder with "a file for each timeline"
    function exportTo(target) {
        var ids = rows.map(function(r) { return r.id }).filter(function(id) { return chosen.indexOf(id) >= 0 })
        if (!oneEach || ids.length < 2) {
            var r = run(/\.otio$/i.test(target) ? target : target + ".otio", ids)
            if (r.ok) close(); else error = r.error
            return r.ok
        }
        // never over an existing file: a folder was chosen, not these names
        var used = []
        for (var i = 0; i < ids.length; i++) {
            var base = target + "/" + fileNameOf(rows.find(function(x) { return x.id === ids[i] }).name)
            var path = base + ".otio"
            for (var n = 2; used.indexOf(path) >= 0 || Backend.fileExists(path); n++) path = base + " " + n + ".otio"
            var e = run(path, [ids[i]])
            if (!e.ok) { error = e.error; return false }
            used.push(path)
        }
        close()
        return true
    }

    FileDialog {
        id: saveDialog
        title: "Export Timeline"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "otio"
        nameFilters: ["OpenTimelineIO (*.otio)"]
        onAccepted: dlg.exportTo(decodeURIComponent(selectedFile.toString().replace("file://", "")))
    }
    FolderDialog {
        id: folderDialog
        title: "Folder for the timeline files"
        onAccepted: dlg.exportTo(decodeURIComponent(selectedFolder.toString().replace("file://", "")))
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        Info { text: "An OpenTimelineIO file holds the cut, not the video files. DaVinci Resolve, Kdenlive and others can open it." }
        TimelineList { model: dlg.rows }
        CheckBox {
            objectName: "otioOneEach"
            enabled: dlg.chosen.length > 1
            text: "A separate file for each timeline (some programs read only the first one)"
            checked: dlg.oneEach
            onToggled: dlg.oneEach = checked
        }
        Info {
            objectName: "otioNotes"
            visible: dlg.notes.length > 0
            text: "This program reads everything back. In other programs:\n\u2022 " + dlg.notes.join("\n\u2022 ")
        }
        Info { visible: dlg.error !== ""; color: "#ff7b72"; text: dlg.error }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button { text: "Cancel"; onClicked: dlg.close() }
            Button {
                objectName: "otioExport"
                text: "Export..."
                enabled: dlg.chosen.length > 0
                onClicked: {
                    if (dlg.oneEach && dlg.chosen.length > 1) { folderDialog.open(); return }
                    var one = dlg.rows.find(function(r) { return r.id === dlg.chosen[0] })
                    var name = dlg.chosen.length === 1 ? one.name : String(Backend.getSetting("project/name", "Timelines"))
                    saveDialog.selectedFile = saveDialog.currentFolder + "/" + encodeURIComponent(dlg.fileNameOf(name) + ".otio")
                    saveDialog.open()
                }
            }
        }
    }
}
