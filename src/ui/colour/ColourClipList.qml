import QtQuick

// The video clips of the project as a flat model for the Colour tab's
// mini-timeline and thumbnail strip, plus the "selection follows the
// playhead" rule. Rebuilt (coalesced) from the TimelinePanel's clipsModel
// while the Colour layout is active; the TimelinePanel itself is not shown
// there, but its models and selection stay the single source of truth.
Item {
    id: root
    visible: false

    property var timelinePanel: null
    property var timelineEngine: null
    property bool active: false
    property alias model: listModel
    property int count: listModel.count
    property real totalSeconds: 0
    property int videoTrackCount: 0
    // Bumped when the ORDER/set of clips changed (not for a mere flag update).
    property int structureRevision: 0

    ListModel { id: listModel }

    function gradeEnabled(effectsText) {
        if (!effectsText || effectsText.indexOf("\"grade\"") < 0) return false
        try {
            var arr = JSON.parse(effectsText)
            for (var i = 0; i < arr.length; i++)
                if (arr[i] && arr[i].type === "grade") return arr[i].enabled !== false && arr[i].nodes && arr[i].nodes.length > 0
        } catch (e) {}
        return false
    }

    function rebuild() {
        if (!timelinePanel) return
        var tm = timelinePanel.tracksModel, cm = timelinePanel.clipsModel
        var rows = {}, nv = 0
        for (var t = 0; t < tm.count; t++) {
            var tr = tm.get(t)
            if (tr.type === "video") rows[tr.trackId] = nv++
        }
        var items = [], end = 0
        for (var i = 0; i < cm.count; i++) {
            var c = cm.get(i)
            if (rows[c.trackId] === undefined) continue
            var kind = c.clipKind || ""
            if (!c.hasVideo && kind !== "title") continue
            var e = c.startTime + c.durationSeconds
            if (e > end) end = e
            items.push({
                clipId: c.clipId, trackId: c.trackId, trackRow: rows[c.trackId],
                start: c.startTime, dur: c.durationSeconds, offset: c.sourceOffset || 0,
                path: c.itemPath || "", name: c.itemName || "", kind: kind,
                graded: gradeEnabled(c.effects || ""), fx: timelinePanel.hasListEffects(c.effects || ""), missing: !!c.mediaMissing
            })
        }
        items.sort(function(a, b) { return a.start !== b.start ? a.start - b.start : a.trackRow - b.trackRow })
        totalSeconds = end
        videoTrackCount = nv

        var same = items.length === listModel.count
        for (var k = 0; same && k < items.length; k++)
            if (listModel.get(k).clipId !== items[k].clipId) same = false
        if (same) {
            for (var j = 0; j < items.length; j++) {
                var it = items[j], cur = listModel.get(j)
                for (var key in it) if (cur[key] !== it[key]) listModel.setProperty(j, key, it[key])
            }
        } else {
            listModel.clear()
            for (var m = 0; m < items.length; m++) listModel.append(items[m])
            structureRevision++
        }
    }

    function indexOfClip(clipId) {
        for (var i = 0; i < listModel.count; i++) if (listModel.get(i).clipId === clipId) return i
        return -1
    }

    // Topmost video track's clip under the time (seconds); -1 = none.
    function indexAt(sec) {
        var best = -1, bestRow = 1e9
        for (var i = 0; i < listModel.count; i++) {
            var c = listModel.get(i)
            if (sec >= c.start && sec < c.start + c.dur && c.trackRow < bestRow) { best = i; bestRow = c.trackRow }
        }
        return best
    }

    // The playhead moved: the selection follows it onto another clip - but a
    // clip that still holds the playhead (or just started, within a small
    // tolerance for the engine's frame snapping) stays selected, so a click
    // on a lower-track clip is not undone by an overlapping upper one.
    function followPlayhead() {
        if (!active || !timelinePanel || !timelineEngine) return
        // A multi-selection (Ctrl/Shift on the strip) stays as it is until the
        // next plain click: following the playhead would collapse it.
        if (timelinePanel.selectedClipIds && timelinePanel.selectedClipIds.length > 1) return
        var sec = timelineEngine.position / 1000.0
        var cur = indexOfClip(timelinePanel.selectedClipId)
        if (cur >= 0) {
            var c = listModel.get(cur)
            if (sec >= c.start - 0.1 && sec < c.start + c.dur) return
        }
        var i = indexAt(sec)
        if (i >= 0) {
            var id = listModel.get(i).clipId
            if (id !== timelinePanel.selectedClipId) timelinePanel.selectOnly(id)
        }
    }

    // The ms to seek to for a clip start: rounded UP. A start like 62.77104 s
    // rounded to 62771 ms lands 0.04 ms before the clip, on the previous clip's
    // last frame (the monitor showed the wrong clip). The epsilon keeps whole-ms
    // starts (4.0 s -> 4000) where they are.
    function startMs(start) { return Math.ceil(start * 1000 - 1e-6) }

    // Where a click puts the playhead: the clip's first frame that shows it alone - after an incoming
    // transition (the previous clip on the same track still overlapping its start, e.g. a dissolve),
    // the transition's end, never a frame that is still mostly the previous clip.
    function firstOwnFrameSec(i) {
        var c = listModel.get(i), t = c.start
        for (var k = 0; k < listModel.count; k++) {
            var o = listModel.get(k)
            if (k === i || o.trackId !== c.trackId) continue
            var e = o.start + o.dur
            if (o.start < c.start && e > t && e < c.start + c.dur) t = e
        }
        return t
    }
    // Click on a clip: select it, playhead to its first own frame.
    function pick(clipId) {
        var i = indexOfClip(clipId)
        if (i < 0) return
        timelinePanel.selectOnly(clipId)
        if (timelineEngine) timelineEngine.seek(startMs(firstOwnFrameSec(i)))
    }

    onActiveChanged: if (active) { rebuild(); followPlayhead() }
    Component.onCompleted: if (active) rebuild()

    Timer { id: coalesce; interval: 40; onTriggered: if (root.active) root.rebuild() }
    Connections {
        target: root.timelinePanel ? root.timelinePanel.clipsModel : null
        function onDataChanged() { coalesce.restart() }
        function onRowsInserted() { coalesce.restart() }
        function onRowsRemoved() { coalesce.restart() }
        function onRowsMoved() { coalesce.restart() }
        function onModelReset() { coalesce.restart() }
    }
    Connections {
        target: root.timelinePanel ? root.timelinePanel.tracksModel : null
        function onDataChanged() { coalesce.restart() }
        function onRowsInserted() { coalesce.restart() }
        function onRowsRemoved() { coalesce.restart() }
        function onModelReset() { coalesce.restart() }
    }
    Connections {
        target: root.timelinePanel
        function onEffectsRevisionChanged() { coalesce.restart() }
    }
    Connections {
        target: root.timelineEngine
        function onPositionChanged() { root.followPlayhead() }
    }
}
