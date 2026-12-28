import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0

// File > Export Timeline...: the kind of file, which timelines, one file or one
// each, and what will be left out.
Window {
    id: dlg
    title: "Export Timeline — GPU Cine Studio"
    width: 560
    height: 520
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

    property var store: null
    property var rows: []
    property var notes: []
    property bool oneEach: false
    property bool embed: false         // the small files with ours
    readonly property var formats: [
        { ext: "gpucst", name: "GPU Cine Studio timelines (*.gpucst)", filter: "GPU Cine Studio timelines (*.gpucst)",
          info: "For another project of this program: everything on the timelines, the timelines inside them and where their media are. The video files are not in it." },
        { ext: "otio", name: "OpenTimelineIO (*.otio)", filter: "OpenTimelineIO (*.otio)",
          info: "The cut, not the video files. DaVinci Resolve, Kdenlive and others can open it." },
        { ext: "fcpxml", name: "Final Cut Pro XML (*.fcpxml)", filter: "Final Cut Pro XML (*.fcpxml)",
          info: "The cut with its dissolves, volumes, positions and zooms, not the video files. For Final Cut Pro and DaVinci Resolve." }
    ]
    property int formatIndex: 0
    readonly property var format: formats[formatIndex]
    readonly property bool own: format.ext === "gpucst"

    // ext: a format to begin with, else the last one used
    function present(ext) {
        error = ""
        for (var i = 0; i < formats.length; i++) if (formats[i].ext === ext) formatIndex = i
        rows = store.listItems().map(function(t) { return { id: t.id, name: t.name, clips: t.clipCount } })
        chosen = [store.activeId]
        open()
    }
    onChosenChanged: look()
    onFormatIndexChanged: look()
    onEmbedChanged: look()
    // what would be left out
    function look() {
        error = ""
        var r = chosen.length ? run("", chosen) : { ok: true, notes: [] }
        notes = r.notes || []
        if (!r.ok) error = r.error
    }

    function run(path, ids) {
        if (!store || !ids.length) return { ok: false, error: "No timeline is chosen.", notes: [] }
        return write(format.ext, path, ids, embed)
    }
    function write(ext, path, ids, embedStills) {
        if (ext === "gpucst") return Backend.exportTimelineFile(path, store.timelineFileData(), ids, embedStills)
        var d = store.otioData(ids)
        return Backend[ext === "fcpxml" ? "exportFcpxml" : "exportOtio"](path, d.timelines, d.media, String(Backend.getSetting("project/name", "")))
    }
    function fileNameOf(name) { return Backend.sanitizeFolderName(name) || "Timeline" }

    // target: the file, or the folder with "a file for each timeline"
    function exportTo(target) {
        var ids = rows.map(function(r) { return r.id }).filter(function(id) { return chosen.indexOf(id) >= 0 })
        if (!oneEach || ids.length < 2) {
            var ending = "." + format.ext
            var r = run(target.toLowerCase().endsWith(ending) ? target : target + ending, ids)
            if (r.ok) close(); else error = r.error
            return r.ok
        }
        // never over an existing file: a folder was chosen, not these names
        var used = []
        for (var i = 0; i < ids.length; i++) {
            var base = target + "/" + fileNameOf(rows.find(function(x) { return x.id === ids[i] }).name)
            var path = base + "." + format.ext
            for (var n = 2; used.indexOf(path) >= 0 || Backend.fileExists(path); n++) path = base + " " + n + "." + format.ext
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
        defaultSuffix: dlg.format.ext
        nameFilters: [dlg.format.filter]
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

        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            Label { text: "File type"; color: "#eff0f1"; font.pixelSize: 13 }
            ComboBox {
                objectName: "exportFormat"
                Layout.fillWidth: true
                model: dlg.formats
                textRole: "name"
                currentIndex: dlg.formatIndex
                onActivated: function(i) { dlg.formatIndex = i }
            }
        }
        Info { text: dlg.format.info }
        CheckBox {
            objectName: "wholeProject"
            text: "Whole project (every timeline)"
            enabled: dlg.rows.length > 0
            checked: dlg.rows.length > 0 && dlg.chosen.length === dlg.rows.length
            onClicked: {
                dlg.chosen = checked ? dlg.rows.map(function(r) { return r.id }) : dlg.store ? [dlg.store.activeId] : []
                checked = Qt.binding(function() { return dlg.rows.length > 0 && dlg.chosen.length === dlg.rows.length })
            }
        }
        TimelineList { model: dlg.rows }
        CheckBox {
            objectName: "oneEach"
            enabled: dlg.chosen.length > 1
            text: "A separate file for each timeline" + (dlg.own ? "" : " (some programs read only the first one)")
            checked: dlg.oneEach
            onToggled: dlg.oneEach = checked
        }
        CheckBox {
            objectName: "embedFiles"
            visible: dlg.own
            text: "With the small files the effects use (LUTs, overlay images)"
            checked: dlg.embed
            onToggled: dlg.embed = checked
        }
        Info {
            objectName: "exportNotes"
            visible: dlg.notes.length > 0
            text: (dlg.own ? "" : dlg.format.ext === "fcpxml" ? "Not in the file (use our own format to keep everything):\n"
                   : "This program reads everything back. In other programs:\n") + "\u2022 " + dlg.notes.join("\n\u2022 ")
        }
        Info { visible: dlg.error !== ""; color: "#ff7b72"; text: dlg.error }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button { text: "Cancel"; onClicked: dlg.close() }
            Button {
                objectName: "exportButton"
                text: "Export..."
                enabled: dlg.chosen.length > 0
                onClicked: {
                    if (dlg.oneEach && dlg.chosen.length > 1) { folderDialog.open(); return }
                    var one = dlg.rows.find(function(r) { return r.id === dlg.chosen[0] })
                    var name = dlg.chosen.length === 1 ? one.name : String(Backend.getSetting("project/name", "Timelines"))
                    saveDialog.selectedFile = saveDialog.currentFolder + "/" + encodeURIComponent(dlg.fileNameOf(name) + "." + dlg.format.ext)
                    saveDialog.open()
                }
            }
        }
    }
}
