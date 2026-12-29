import QtQuick
import VideoEditor 1.0

// The parts of the file in a clip monitor: its own In / Out (Backend.binMarks()) and
// what the timelines use of it (ProjectBinModel.partsOf()). Plays one of them, steps
// through where they start. For the monitors of Editing and Logging.
Item {
    id: parts
    visible: false
    property string itemId: ""              // the bin's file, "" = none
    property var bar: null                  // MonitorSeekBar
    property var range: null                // SourceMonitor.range: only this part is shown
    property string activeTimeline: ""
    property real fps: rate(fileRev >= 0 && itemId !== "" ? Backend.projectBinModel.data(Backend.projectBinModel.indexFromItemId(itemId), ProjectBinModel.FrameRateRole) : "")
    property int rev: 0                     // marks, timelines
    property int fileRev: 0                 // what is known of the file
    readonly property real frameMs: 1000 / fps
    readonly property var player: bar ? bar.engine : null

    readonly property var marks: (rev, itemId !== "" ? Backend.binMarks(itemId) : [-1, -1])
    readonly property real markStart: marks[0] >= 0 && !range ? marks[0] * frameMs : -1
    readonly property real markEnd: marks[1] >= 0 && !range ? (marks[1] + 1) * frameMs : -1
    // the used ones, each once, from the front: [{ off, len (s), row, folder, timelineId }]
    readonly property var used: (rev, itemId !== "" && !range ? Backend.projectBinModel.partsOf(itemId) : [])
    readonly property bool marked: markStart >= 0 || markEnd >= 0
    readonly property bool any: !!range || marked || used.length > 0
    readonly property var starts: {
        var all = used.map(function(u) { return u.off * 1000 })
        if (markStart >= 0) all.push(markStart)
        return all.sort(function(a, b) { return a - b }).filter(function(x, i) { return i === 0 || x - all[i - 1] > frameMs / 2 })
    }

    // "29.97" stands for 30000/1001 (see FrameRate.h)
    function rate(text) {
        var v = parseFloat(text), n = [24, 30, 48, 60, 120]
        for (var i = 0; i < n.length; i++) if (Math.abs(v - n[i] * 1000 / 1001) < 0.0105) return n[i] * 1000 / 1001
        return v > 0 ? v : 25
    }
    // The part the button plays: the marked one, else the used one that starts here,
    // else the one that is shown here, else the first.
    function current() {
        if (range) return [range.off * 1000, (range.off + range.dur) * 1000]
        if (marked) return [markStart >= 0 ? markStart : 0, markEnd >= 0 ? markEnd : bar.hi]
        var at = bar.shownMs, u = used.filter(function(x) { return Math.abs(x.off * 1000 - at) <= frameMs * 1.5 })[0]
                || used.filter(function(x) { return x.off * 1000 <= at && at < (x.off + x.len) * 1000 })[0] || used[0]
        return u ? [u.off * 1000, (u.off + u.len) * 1000] : null
    }
    property var playing: null              // [from, to] (ms) while it plays one
    function play() {
        var p = any ? current() : null
        if (!p) return
        player.pause()
        playing = p
        bar.resume = true
        go(p[0])
    }
    function go(ms) { bar.seekTo(Math.ceil(Math.round(ms / frameMs) * frameMs - 1e-6)) }     // the start of the nearest frame
    function step(dir) {
        var at = bar.shownMs, l = starts.filter(function(s) { return dir > 0 ? s > at + frameMs * 0.75 : s < at - frameMs * 0.75 })
        if (l.length === 0) return
        playing = null
        go(dir > 0 ? l[0] : l[l.length - 1])
    }
    onItemIdChanged: playing = null
    onRangeChanged: playing = null
    Timer {
        interval: 10
        repeat: true
        running: parts.playing !== null && !!parts.player && parts.player.playing && !parts.bar.busy
        onTriggered: {
            var at = parts.player.currentPosition(), p = parts.playing
            if (at < p[0] - 200 || at > p[1] + 500) { parts.playing = null; return }     // the user went elsewhere
            if (at < p[1] - 25) return
            parts.playing = null
            parts.player.pause()
            parts.go(p[1] - parts.frameMs)
        }
    }
    // stopped by hand
    Connections {
        target: parts.player
        ignoreUnknownSignals: true
        function onPlayingChanged() { if (!parts.player.playing && !parts.bar.busy && !parts.bar.resume) parts.playing = null }
    }
    Connections { target: Backend; function onBinMarksChanged() { parts.rev++ } }
    Connections {
        target: Backend.projectBinModel
        function onTimelineClipsSynced() { parts.rev++ }
        function onDataChanged() { if (parts.shown) parts.fileRev++ }
    }
    readonly property bool shown: !!bar && bar.visible

    // The row of "Virtual": the clip, or the file above its clips when there are more.
    function virtualRow() {
        if (range) return range.rowId
        var l = used.filter(function(u) { return u.timelineId === activeTimeline })
        if (l.length === 0) l = used
        return l.length === 0 ? "" : used.length === 1 ? l[0].row : l[0].folder
    }
}
