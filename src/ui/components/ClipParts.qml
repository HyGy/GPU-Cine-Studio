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
    property var clip: null                 // SourceMonitor.clip: a timeline clip's part is meant, the others do not count
    property var range: null                // ... and only it is shown
    property string activeTimeline: ""
    property real fps: rate(fileRev >= 0 && itemId !== "" ? Backend.projectBinModel.data(Backend.projectBinModel.indexFromItemId(itemId), ProjectBinModel.FrameRateRole) : "")
    property bool timelinesOnly: false      // the kept ones are not drawn and not stepped to
    property int rev: 0                     // marks, timelines
    property int fileRev: 0                 // what is known of the file
    readonly property real frameMs: 1000 / fps
    readonly property var player: bar ? bar.engine : null

    readonly property var marks: (rev, itemId !== "" ? Backend.binMarks(itemId) : [-1, -1])
    readonly property real markStart: marks[0] >= 0 && !clip ? marks[0] * frameMs : -1
    readonly property real markEnd: marks[1] >= 0 && !clip ? (marks[1] + 1) * frameMs : -1
    // the used ones, each once, from the front: [{ off, len (s), row, folder, timelineId }]
    readonly property var used: (rev, itemId !== "" && !clip ? Backend.projectBinModel.partsOf(itemId) : [])
    // ... and those kept from In to Out: [{ id, name, off, len }]
    readonly property var allKept: (rev, itemId !== "" && !clip ? Backend.projectBinModel.keptParts(itemId) : [])
    readonly property var kept: timelinesOnly ? [] : allKept
    // As they are drawn, the kept ones first: a part goes into the first row where it lies over none, at most
    // four rows (the number beside them counts all).
    readonly property var lanes: {
        if (clip) return range ? [] : [[{ off: clip.off, len: clip.dur }]]
        var rows = []
        var from = 0
        function put(u) {
            for (var i = from; i < rows.length; i++) {
                var last = rows[i][rows[i].length - 1]
                if (last.off + last.len <= u.off + 0.0005) { rows[i].push(u); return }
            }
            if (rows.length < 4) rows.push([u])
        }
        kept.forEach(put)
        from = rows.length          // never in one row with a used one
        used.forEach(put)
        return rows
    }
    readonly property bool marked: markStart >= 0 || markEnd >= 0
    readonly property bool any: !!clip || marked || used.length + kept.length > 0
    readonly property var starts: {
        var all = clip ? [clip.off * 1000] : used.concat(kept).map(function(u) { return u.off * 1000 })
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
        if (clip) return [clip.off * 1000, (clip.off + clip.dur) * 1000]
        if (marked) return [markStart >= 0 ? markStart : 0, markEnd >= 0 ? markEnd : bar.hi]
        var used = parts.kept.concat(parts.used)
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
    onClipChanged: playing = null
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
        return clip ? clip.rowId : rowOf(used)
    }
    function rowOf(all) {
        var l = all.filter(function(u) { return u.timelineId === activeTimeline })
        if (l.length === 0) l = all
        return l.length === 0 ? "" : all.length === 1 ? l[0].row : l[0].folder
    }
}
