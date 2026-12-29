import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// The sign of a Project Bin row whose file has a transcript, or is getting one.
// A click opens the transcript in the Logging workspace.
Text {
    id: mark
    property var store: null                // TranscriptStore
    property string path: ""                // "" = the row cannot have one
    readonly property string file: path !== "" ? Speech.plainPath(path) : ""
    property bool selected: false           // the row is lit
    signal openRequested()
    readonly property bool working: !!store && file !== "" && store.running === file
    readonly property bool queued: !!store && file !== "" && (store.revision, store.waiting(file))
    readonly property bool has: !!store && file !== "" && (store.revision, Speech.has(file))

    visible: working || queued || has
    text: working ? Math.round(store.progress * 100) + "%" : queued ? "\u2026t" : "\u201ct\u201d"
    font.pixelSize: working ? 10 : 12
    font.bold: true
    color: selected ? "white" : has && !working && !queued ? "#e0b060" : "#4a9eff"

    // (read when the mouse is there: it opens the text's file)
    function about() {
        if (working) return "Being transcribed"
        if (queued) return "Waits to be transcribed"
        return "Transcript: " + store.versions(file).map(function(v) { return v.name }).join("; ")
    }
    MouseArea {
        id: mouse
        anchors.fill: parent
        anchors.margins: -3
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: mark.openRequested()
    }
    ToolTip.visible: mouse.containsMouse
    ToolTip.delay: 500
    ToolTip.text: mouse.containsMouse ? about() + "\nClick: open it in Logging" : ""
}
