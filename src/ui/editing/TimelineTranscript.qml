import QtQuick
import VideoEditor 1.0

// What is said at the playhead: the transcripts of the clips that are heard
// there (sound clips on tracks that are not muted), each at its own place in its file.
QtObject {
    id: root
    property var panel: null                // TimelinePanel
    property var store: null                // TranscriptStore
    property real seconds: 0
    property bool active: false
    property int stamp: 0
    // [{ from, to, off, path }] of the clips with a text, tracks from the top
    readonly property var heard: {
        stamp
        if (!active || !panel || !store) return []
        store.revision
        var out = [], cm = panel.clipsModel, m = Backend.projectBinModel, muted = []
        for (var t = 0; t < panel.tracksModel.count; t++) muted.push(panel.effectiveAudioMuted(t))
        for (var i = 0; i < cm.count; i++) {
            var c = cm.get(i), track = panel.trackIndexById[c.trackId]
            if (!c.hasAudio || c.hasVideo || c.clipKind === "title" || c.clipKind === "timeline" || track === undefined || muted[track]) continue
            var id = panel.sourceItemOf(c.clipId)
            var path = id !== "" ? m.data(m.indexFromItemId(id), ProjectBinModel.PathRole) : ""
            if (path && store.of(path)) out.push({ from: c.startTime, to: c.startTime + c.durationSeconds, off: c.sourceOffset || 0, speed: c.speed || 1, path: path, track: track })
        }
        return out.sort(function(a, b) { return a.track - b.track || a.from - b.from })
    }
    readonly property string text: {
        var out = [], s = seconds + 0.001
        for (var i = 0; i < heard.length && out.length < 2; i++) {
            var h = heard[i]
            if (s < h.from || s >= h.to) continue
            var l = store.textAt(h.path, (s - h.from) * h.speed + h.off)
            if (l !== "" && out.indexOf(l) < 0) out.push(l)
        }
        return out.join("\n")
    }
    function touch() { stamp++ }
    // (a drag changes a row many times: once per round of events is enough)
    property Connections clips: Connections {
        target: root.active && root.panel ? root.panel.clipsModel : null
        function onDataChanged() { Qt.callLater(root.touch) }
        function onCountChanged() { Qt.callLater(root.touch) }
    }
    property Connections tracks: Connections {
        target: root.active && root.panel ? root.panel.tracksModel : null
        function onDataChanged() { Qt.callLater(root.touch) }
        function onCountChanged() { Qt.callLater(root.touch) }
    }
}
