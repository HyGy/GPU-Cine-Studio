import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// Above the Project Bin's tree: words that the names of the files (or what is said
// in them) must have, and switches for what the files must be. All of it together;
// the folders of what is left stay, open. One filter for all tabs; of the timelines
// only the name counts.
ColumnLayout {
    id: root
    property var tabs: null                 // BinTabs
    property var store: null                // TranscriptStore
    property var objects: null              // ObjectStore
    property bool said: false               // the words are looked for in the transcripts
    property var on: []                     // names of the switches that are on
    readonly property var words: bare(field.text).split(" ").filter(function(w) { return w !== "" })
    readonly property bool active: words.length > 0 || on.length > 0
    readonly property var switches: [
        { id: "text", name: "Transcript", tip: "Only files with a transcript" },
        { id: "objects", name: "Objects", tip: "Only videos in which an object was selected (Logging, Objects tab)" },
        { id: "fx", name: "Effects", tip: "Only what has an effect on a timeline" },
        { id: "grade", name: "Grade", tip: "Only what has a colour grade on a timeline" },
        { id: "used", name: "Used", tip: "Only what is on a timeline" },
        { id: "unused", name: "Not used", tip: "Only what is on no timeline" }]
    property var texts: new Map()           // file -> its transcript, as bare() makes it
    spacing: 4

    onWordsChanged: later.restart()
    onSaidChanged: if (words.length > 0) later.restart()
    onOnChanged: later.restart()
    function clear() { field.text = ""; on = []; run() }
    function flip(id) {
        var other = { used: "unused", unused: "used" }[id]
        on = on.indexOf(id) >= 0 ? on.filter(function(x) { return x !== id }) : on.filter(function(x) { return x !== other }).concat([id])
    }
    // Small and capital letters and accents do not matter.
    function bare(s) { return s.normalize("NFD").replace(/[\u0300-\u036f]/g, "").toLowerCase().replace(/\s+/g, " ") }
    function cameraOf(file) { return file !== "" && /\.(mp4|mov|m4v|qt)$/i.test(file) ? Cameras.modelOf(file) : "" }       // (read from the file the first time: onModelRead)
    function hasWords(s) { return words.every(function(w) { return s.indexOf(w) >= 0 }) }
    function textOf(file) {
        if (file === "" || !store || !Speech.has(file)) return ""
        if (!texts.has(file)) { var t = store.of(file); texts.set(file, t ? bare(t.lines.map(function(l) { return l.text }).join(" ")) : "") }
        return texts.get(file)
    }
    function run() {
        later.stop()
        if (!tabs) return
        if (!active) { tabs.binModel.showAll(); return }
        var above = new Map(), named = new Set(), ids = new Set(), byName = words.length > 0 && !said
        Backend.projectBinModel.filterRows().forEach(function(r) {      // (a folder comes before what is in it)
            above.set(r.id, r.parent)
            var called = !byName || named.has(r.parent) || hasWords(bare(r.name + " " + cameraOf(r.path)))
            if (r.folder) {
                if (byName && called) { named.add(r.id); if (on.length > 0) return } else return
            } else if (r.timeline) {
                if (!called) return
            } else {
                if (r.file && byName && called) named.add(r.id)        // a file in "Virtual": its parts come along
                if (!called || said && words.length > 0 && !hasWords(textOf(r.path))) return
                if (!on.every(function(s) { return s === "text" ? r.path !== "" && Speech.has(r.path) : s === "objects" ? r.path !== "" && !!objects && objects.of(Speech.plainPath(r.path)).length > 0 : s === "unused" ? !r.used : r[s] === true })) return
            }
            for (var id = r.id; id !== "" && !ids.has(id); id = above.get(id) || "") ids.add(id)
        })
        tabs.binModel.show(Array.from(ids))
    }
    Timer { id: later; interval: 120; onTriggered: root.run() }
    Connections {
        target: Backend.projectBinModel
        enabled: root.active
        function onRowsInserted() { later.restart() }
        function onRowsRemoved() { later.restart() }
        function onDataChanged() { later.restart() }
        function onModelReset() { later.restart() }
    }
    Connections {
        target: Cameras
        enabled: root.active && !root.said
        function onModelRead() { later.restart() }
    }
    Connections {
        target: root.objects
        function onRevisionChanged() { if (root.on.indexOf("objects") >= 0) later.restart() }
    }
    Connections {
        target: root.store
        function onRevisionChanged() { root.texts = new Map(); if (root.active) later.restart() }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        TextField {
            id: field
            objectName: "binFilterField"
            Layout.fillWidth: true
            Layout.preferredHeight: 26
            placeholderText: root.said ? "Search in transcripts..." : "Search names, cameras..."
            color: "white"
            font.pixelSize: 12
            topPadding: 2; bottomPadding: 2; rightPadding: 22
            selectByMouse: true
            // Enter: back to the list; Esc: empty, then back
            onAccepted: Backend.shortcuts.releaseTextFocus()
            Keys.onEscapePressed: { if (text !== "") text = ""; else Backend.shortcuts.releaseTextFocus() }
            background: Rectangle { color: "#1e1e1e"; border.color: field.activeFocus ? "#4a9eff" : "#3a3a3a"; radius: 3 }
            Text {
                objectName: "binFilterClear"
                visible: root.active
                anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter }
                text: "\u2715"; color: clearArea.containsMouse ? "white" : "#8a8f96"; font.pixelSize: 11
                MouseArea { id: clearArea; anchors.fill: parent; anchors.margins: -5; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: root.clear() }
                ToolTip.visible: clearArea.containsMouse
                ToolTip.delay: 500
                ToolTip.text: "Show everything"
            }
        }
        Chip { objectName: "binFilterSaid"; text: "\u201ct\u201d"; lit: root.said; tip: "Look for the words in what is said in the files (their transcripts), not in the names"; onPicked: root.said = !root.said }
    }
    Flow {
        Layout.fillWidth: true
        visible: !!root.tabs && root.tabs.section !== "timelines"
        spacing: 3
        Repeater {
            model: root.switches
            Chip {
                required property var modelData
                objectName: "binFilter_" + modelData.id
                text: modelData.name
                tip: modelData.tip
                lit: root.on.indexOf(modelData.id) >= 0
                onPicked: root.flip(modelData.id)
            }
        }
    }

    component Chip: Rectangle {
        id: chip
        property string text: ""
        property string tip: ""
        property bool lit: false
        signal picked()
        implicitWidth: label.implicitWidth + 12
        implicitHeight: 20
        radius: 3
        color: lit ? "#2f5d8c" : area.containsMouse ? "#3c4247" : "#26292c"
        border.color: lit ? "#4a9eff" : "#3a3a3a"
        Text { id: label; anchors.centerIn: parent; text: chip.text; color: chip.lit ? "white" : "#b8bcc2"; font.pixelSize: 11 }
        MouseArea { id: area; anchors.fill: parent; hoverEnabled: true; onClicked: chip.picked() }
        ToolTip.visible: area.containsMouse
        ToolTip.delay: 500
        ToolTip.text: tip
    }
}
