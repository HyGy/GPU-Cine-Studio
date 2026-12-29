import QtQuick
import VideoEditor 1.0

// In / Out of a whole file of the Project Bin in Logging, and the way of a part of
// it to the timeline. The marks are the ones of Editing's Clip Monitor: frames of
// the source, the Out frame included, one pair per bin item (Backend.binMarks).
Item {
    id: root
    visible: false
    property string file: ""
    property real seconds: 0                // its length
    property var editor: null               // EditingWorkspace; null = not loaded yet
    property var store: null                // TranscriptStore: Undo of the marks
    property var tc: function(s) { return s.toFixed(2) }

    property int rev: 0
    Connections { target: Backend; function onBinMarksChanged() { root.rev++ } }
    Connections {
        target: Backend.projectBinModel
        function onDataChanged() { root.rev++ }
        function onRowsInserted() { root.rev++ }
        function onRowsRemoved() { root.rev++ }
        function onModelReset() { root.rev++ }
    }
    readonly property string itemId: (rev, file === "" ? "" : Backend.projectBinModel.itemIdForPath(file))
    readonly property bool usable: itemId !== "" && seconds > 0 && !!editor
    readonly property real fps: (rev, editor ? editor.sourceMonitor.fpsOf(itemId) : 30)
    readonly property int frames: Math.max(1, Math.floor(seconds * fps + 0.5))
    readonly property var marks: (rev, usable ? Backend.binMarks(itemId) : [-1, -1])
    readonly property real markStart: marks[0] >= 0 ? marks[0] * 1000 / fps : -1            // ms, for the seek bar
    readonly property real markEnd: marks[1] >= 0 ? (marks[1] + 1) * 1000 / fps : -1
    readonly property string lengthText: marks[0] < 0 && marks[1] < 0 ? ""
        : "In-Out " + tc(((marks[1] >= 0 ? marks[1] + 1 : frames) - Math.max(0, marks[0])) / fps)

    // One of them alone: the other one stays as long as the order is right.
    function setIn(f) { Backend.setBinMarks(itemId, f, marks[1] >= 0 && f > marks[1] ? -1 : marks[1]) }
    function setOut(f) { Backend.setBinMarks(itemId, marks[0] >= 0 && f < marks[0] ? -1 : marks[0], f) }
    function whole(from, to) { return editor.sourceMonitor.wholeFrames(from, to, fps, 0, frames) }
    function noted(label, change) {
        if (!usable) return
        var id = itemId, old = [marks[0], marks[1]]
        change()
        var now = Backend.binMarks(id)
        if (now[0] !== old[0] || now[1] !== old[1])
            store.remember(file, label, function() { Backend.setBinMarks(id, old[0], old[1]) })
    }
    function markIn(s) { noted("Set In", function() { setIn(whole(s, s).first) }) }
    function markOut(s) { noted("Set Out", function() { setOut(whole(Math.max(0, s - 0.5 / fps), s).end - 1) }) }
    function markPart(from, to) { noted("Set In/Out", function() { var f = whole(from, to); Backend.setBinMarks(itemId, f.first, f.end - 1) }) }

    // Returns what became of it: the timeline is not in view here.
    function place(from, to, atEnd) {
        if (!usable) return "The file is not in the Project Bin."
        var m = Backend.projectBinModel, i = m.indexFromItemId(itemId), f = whole(from, to), panel = editor.timelinePanel
        var o = { sourceItemId: itemId, itemName: m.data(i, ProjectBinModel.NameRole), itemPath: m.data(i, ProjectBinModel.PathRole),
                  sourceOffset: f.first / fps, durationSeconds: (f.end - f.first) / fps }
        panel.lastNotice = ""
        if (!panel.insertAtPlayhead(o, atEnd)) return panel.lastNotice || "It could not be placed."
        return "Placed on " + o.videoTrackId + " at " + editor.sourceMonitor.tc(o.startTime) + " of the timeline."
    }
}
