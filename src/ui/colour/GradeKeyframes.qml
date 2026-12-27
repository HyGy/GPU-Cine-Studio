import QtQuick
import VideoEditor 1.0
import "GradeKeys.js" as GK

// The time side of the Colour tab's keyframes: where the playhead is in the
// selected clip (MEDIA time, on the timeline's frame grid), the Auto-Keyframe
// switches and the edits of the nodes' tracks (GradeKeys.js), each ONE undo step.
// nodeId "" = every node (the Master track), track "" = every track of the node.
QtObject {
    id: root
    property var timelinePanel: null
    property var timelineEngine: null
    property var ops: null
    property var store: null
    property string clipId: ""
    property bool active: false

    // Auto-Keyframe of a node's track (Resolve): on = a change makes a dynamic keyframe
    // at the playhead; off (as the app starts) = it changes the keyframe left of the
    // playhead. "clip/node/track" -> true, track "*" = the whole node.
    property var autoOn: ({})
    function isAuto(nodeId, track) {
        var k = clipId + "/" + nodeId + "/"
        return autoOn[k + "*"] === true || (track !== "" && autoOn[k + track] === true)
    }
    function setAuto(nodeId, track, on) {
        var k = clipId + "/" + nodeId + "/", all = autoOn[k + "*"] === true, next = {}
        for (var a in autoOn) if (track !== "" || a.indexOf(k) !== 0) next[a] = autoOn[a]
        if (track === "") next[k + "*"] = on
        else {
            if (all) {                      // one track leaves the node's switch: the others stay on
                next[k + "*"] = false
                GK.tracks(node(nodeId)).forEach(function(t) { next[k + t.id] = true })
            }
            next[k + track] = on
        }
        autoOn = next
    }

    readonly property real fps: {
        timingRev                               // read again whenever the tab is opened
        var s = String(Backend.getSetting("project/fps", "30"))
        var p = s.split("/")
        var f = p.length === 2 ? parseFloat(p[0]) / parseFloat(p[1]) : parseFloat(s)
        return f > 0 ? f : 30
    }
    readonly property real speed: timing ? timing.speed : 1
    readonly property real eps: 0.5 / fps * speed        // half a frame of the timeline, in media time

    readonly property var timing: {
        timelinePanel ? timelinePanel.effectsRevision : 0
        timingRev
        return timelinePanel && clipId !== "" ? timelinePanel.clipTiming(clipId) : null
    }
    property int timingRev: 0
    readonly property real mediaStart: timing ? timing.sourceOffset : 0
    readonly property real duration: timing ? timing.durationSeconds * speed : 0

    // Media time under the playhead; while playing refreshed ten times a second.
    property real time: 0
    function mediaAt(sec) {                    // timeline seconds -> media time inside the clip
        if (!timing) return 0
        var frame = Math.round((sec - timing.startTime) * fps)
        var last = Math.max(0, Math.round(timing.durationSeconds * fps) - 1)
        return timing.sourceOffset + Math.max(0, Math.min(last, frame)) / fps * timing.speed
    }
    function timelineAt(media) { return timing ? timing.startTime + (media - timing.sourceOffset) / timing.speed : 0 }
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

    function when(nodeId) {
        refresh()
        return { t: time, eps: eps, start: mediaStart, auto: function(track) { return root.isAuto(nodeId, track) } }
    }

    function node(nodeId) {
        timelinePanel ? timelinePanel.effectsRevision : 0
        ops ? ops.clipId : ""
        return ops && nodeId ? ops.node(nodeId) : null
    }
    function nodes() {
        timelinePanel ? timelinePanel.effectsRevision : 0
        var g = ops && ops.clipId !== "" ? ops.grade() : null
        return g ? g.nodes : []
    }
    function keysOf(nodeId, track) {
        if (nodeId === "") return GK.keys(nodes().map(function(n) { return n.params || {} }), "", eps)
        var n = node(nodeId)
        return n ? GK.keys(n.params, track, eps) : []
    }

    // One undo step over several places. targets: [{node, track, ...}]; fn(params, target, node) -> params.
    // Locked nodes stay as they are.
    function editAll(label, targets, fn) {
        if (store) store.flush()
        if (!ops || (timelinePanel && timelinePanel.isClipLocked(clipId))) return false
        return ops.edit(label, function(g) {
            var before = JSON.stringify(g)
            targets.forEach(function(t) {
                g.nodes.forEach(function(n) {
                    if (n.locked || (t.node !== "" && t.node !== n.id)) return
                    var p = fn(n.params || {}, t, n)
                    if (JSON.stringify(p) !== JSON.stringify(n.params || {})) n.params = p
                })
            })
            return JSON.stringify(g) !== before
        })
    }
    // A keyframe that is also there as part of the node's / the Master's: once is enough.
    function distinct(list) {
        return list.filter(function(a) {
            return !list.some(function(b) {
                return b !== a && Math.abs(a.t - b.t) < root.eps
                       && ((b.node === "" && a.node !== "") || (b.node === a.node && b.track === "" && a.track !== ""))
            })
        })
    }
    function add(nodeId, track, hold) {
        var w = when(nodeId)
        return editAll(hold ? "Add static keyframe" : "Add dynamic keyframe", [{ node: nodeId, track: track }], function(p, t, n) {
            if (t.track !== "") return GK.addKey(p, t.track, w, hold)
            GK.tracks(n).forEach(function(tr) { if (tr.id === "color" || GK.hasNumbers(p, tr.id)) p = GK.addKey(p, tr.id, w, hold) })
            return p
        })
    }
    // list: [{node, track, t}]
    function remove(list) {
        return editAll(list.length > 1 ? "Remove keyframes" : "Remove keyframe", distinct(list),
                       function(p, k) { return GK.removeKey(p, k.track, k.t, eps, mediaStart) })
    }
    function removeAll(nodeId, track) {
        var t = when(nodeId).t
        return editAll("Remove all keyframes", [{ node: nodeId, track: track }], function(p, k) { return GK.clear(p, k.track, t) })
    }
    function move(list, dt) {
        var places = []                     // one entry per track, with all its times
        distinct(list).forEach(function(k) {
            var at = places.filter(function(q) { return q.node === k.node && q.track === k.track })[0]
            if (at) at.times.push(k.t)
            else places.push({ node: k.node, track: k.track, times: [k.t] })
        })
        return editAll(list.length > 1 ? "Move keyframes" : "Move keyframe", places, function(p, k) { return GK.moveKeys(p, k.track, k.times, dt, eps) })
    }
    function setHold(list, hold) {
        return editAll(hold ? "Change to static keyframe" : "Change to dynamic keyframe", distinct(list),
                       function(p, k) { return GK.setHold(p, k.track, k.t, hold, eps) })
    }

    // The nearest keyframe of the node ("" = of all) before (dir < 0) / after the playhead; NaN = none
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
