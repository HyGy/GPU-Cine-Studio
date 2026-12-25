import QtQuick
import VideoEditor 1.0
import "GradeKeys.js" as GK

// The time side of the Colour tab's keyframes: where the playhead is in the
// selected clip (MEDIA time, on the timeline's frame grid), the Auto switch and
// the edits of a node's tracks (GradeKeys.js), each ONE undo step.
QtObject {
    id: root
    property var timelinePanel: null
    property var timelineEngine: null
    property var ops: null
    property var store: null
    property string clipId: ""
    property bool active: false

    // on: a change in a track with keyframes makes one at the playhead; off: it
    // changes the keyframe left of the playhead (Resolve)
    property bool auto: String(Backend.getSetting("colour/autoKeyframe", true)) === "true"
    function setAuto(on) { auto = on; Backend.setSetting("colour/autoKeyframe", on) }

    readonly property real fps: {
        timingRev                               // read again whenever the tab is opened
        var s = String(Backend.getSetting("project/fps", "30"))
        var p = s.split("/")
        var f = p.length === 2 ? parseFloat(p[0]) / parseFloat(p[1]) : parseFloat(s)
        return f > 0 ? f : 30
    }
    readonly property real eps: 0.5 / fps

    readonly property var timing: {
        timelinePanel ? timelinePanel.effectsRevision : 0
        timingRev
        return timelinePanel && clipId !== "" ? timelinePanel.clipTiming(clipId) : null
    }
    property int timingRev: 0
    readonly property real mediaStart: timing ? timing.sourceOffset : 0
    readonly property real duration: timing ? timing.durationSeconds : 0

    // Media time under the playhead; while playing refreshed ten times a second.
    property real time: 0
    function mediaAt(sec) {                    // timeline seconds -> media time inside the clip
        if (!timing) return 0
        var frame = Math.round((sec - timing.startTime) * fps)
        var last = Math.max(0, Math.round(timing.durationSeconds * fps) - 1)
        return timing.sourceOffset + Math.max(0, Math.min(last, frame)) / fps
    }
    function timelineAt(media) { return timing ? timing.startTime + (media - timing.sourceOffset) : 0 }
    function refresh() { time = mediaAt(timelineEngine ? timelineEngine.position / 1000 : 0) }
    onTimingChanged: refresh()
    onActiveChanged: { timingRev++; refresh() }
    property Connections follow: Connections {
        target: root.active ? root.timelineEngine : null
        function onPositionChanged() { if (!root.timelineEngine.playing) root.refresh() }
        function onPlayingChanged() { root.refresh() }
    }
    property Timer playTimer: Timer {
        interval: 100; repeat: true
        running: root.active && !!root.timelineEngine && root.timelineEngine.playing
        onTriggered: root.refresh()
    }

    function when() { refresh(); return { t: time, eps: eps, auto: auto } }

    function node(nodeId) {
        timelinePanel ? timelinePanel.effectsRevision : 0
        ops ? ops.clipId : ""
        return ops && nodeId ? ops.node(nodeId) : null
    }
    function keysOf(nodeId, track) { var n = node(nodeId); return n ? GK.keys(n.params, track, eps) : [] }

    function edit(nodeId, label, fn) {
        if (store) store.flush()
        var n = node(nodeId)
        if (!n || n.locked || (timelinePanel && timelinePanel.isClipLocked(clipId))) return false
        var p = fn(n.params || {})
        if (JSON.stringify(p) === JSON.stringify(n.params || {})) return false
        return ops.edit(label, function(g) { g.nodes[ops.nodeIndex(g, nodeId)].params = p; return true })
    }
    function toggle(nodeId, track) {
        var w = when()
        if (GK.keyAt(keysOf(nodeId, track), w.t, eps) >= 0) return remove(nodeId, track, w.t)
        return edit(nodeId, "Add keyframe", function(p) { return GK.addKey(p, track, w) })
    }
    function remove(nodeId, track, t) { return edit(nodeId, "Remove keyframe", function(p) { return GK.removeKey(p, track, t, eps) }) }
    function removeAll(nodeId, track) { return edit(nodeId, "Remove all keyframes", function(p) { return GK.clear(p, track, when().t) }) }
    function move(nodeId, track, from, to) { return edit(nodeId, "Move keyframe", function(p) { return GK.moveKey(p, track, from, to, eps) }) }
    function setHold(nodeId, track, t, hold) {
        return edit(nodeId, hold ? "Change to static keyframe" : "Change to dynamic keyframe", function(p) { return GK.setHold(p, track, t, hold, eps) })
    }

    // The nearest keyframe of the node before (dir < 0) / after the playhead; NaN = none
    function neighbour(nodeId, track, dir) {
        var ks = keysOf(nodeId, track || ""), t = time, best = NaN
        ks.forEach(function(k) {
            if (dir < 0 ? k.t < t - eps : k.t > t + eps)
                if (isNaN(best) || Math.abs(k.t - t) < Math.abs(best - t)) best = k.t
        })
        return best
    }
    function jump(nodeId, dir) {
        refresh()
        var t = neighbour(nodeId, "", dir)
        if (isNaN(t) || !timelineEngine) return false
        seekTo(t)
        return true
    }
    function seekTo(media) { timelineEngine.seek(Math.round(timelineAt(media) * 1000)) }
}
