import QtQuick
import VideoEditor 1.0
import "GradeKeys.js" as GK
import "WindowTrack.js" as WT

// Follows a window of a grade node (src/core/WindowTracker.h) and writes the track
// into the clip's grade: one undo step. For the Tracker palette and, for any clip,
// the AI tool track_window.
Item {
    id: task
    property var timelinePanel: null
    property var store: null             // ColourStaticStore: what is edited there is written first

    property var job: null               // {clipId, nodeId, window, at, ...}
    property var result: null            // of the last one, until result_() took it
    readonly property bool running: job !== null
    signal done(var result)              // {ok, message, ...}

    function no(code, message) { return { error: { code: code, message: message } } }

    // What can be followed of this clip: {path, from, to (media), start (timeline), speed} or {why}
    function media(clipId) {
        if (clipId === timelinePanel.timelineGradeId) return { why: "The windows of the Timeline grade cannot be tracked: it has no file of its own. Track the clip's window." }
        var row = timelinePanel.findClipRowById(clipId)
        if (row < 0) return { why: "There is no clip." }
        var c = timelinePanel.clipsModel.get(row)
        if (c.clipKind) return { why: c.clipKind === "timeline" ? "A window on a clip made of a timeline cannot be tracked: open that timeline and track there." : "Titles have nothing to track." }
        if (!c.hasVideo || !c.itemPath) return { why: "The clip has no picture." }
        var t = timelinePanel.clipTiming(clipId)
        return { path: c.itemPath, from: t.sourceOffset, to: t.sourceOffset + t.durationSeconds * t.speed, start: t.startTime, speed: t.speed }
    }
    function node(clipId, nodeId) {
        var g = timelinePanel.clipGrade(clipId)
        return g ? g.nodes.filter(function(n) { return n.id === nodeId })[0] || null : null
    }

    // o: {clipId, nodeId, window (index), at (media time), direction, oneFrame, pan, tilt, zoom, rotate}
    function start(o) {
        if (job || Tracker.running) return no("busy", "A window is being tracked already.")
        if (store) store.flush()
        var m = media(o.clipId)
        if (m.why) return no("invalid_argument", m.why)
        if (timelinePanel.lockedClipIds.has(o.clipId)) return no("track_locked", "The clip is on a locked track.")
        var n = node(o.clipId, o.nodeId), ws = n && n.params ? n.params.windows || [] : []
        if (!n) return no("not_found", "The clip has no node " + o.nodeId + ".")
        if (n.locked) return no("conflict", "The node is locked.")
        if (!ws[o.window]) return no("not_found", "The node has no window " + o.window + ".")
        if (![o.pan, o.tilt, o.zoom, o.rotate].some(function(v) { return v !== false })) return no("invalid_argument", "Nothing to follow: Pan, Tilt, Zoom or Rotate is needed.")
        var at = Math.max(m.from, Math.min(m.to - 0.001, o.at))
        var w = WT.shown(GK.resolve(ws[o.window], at))
        if (w.aspect === undefined) w.aspect = 50
        var j = { clipId: o.clipId, nodeId: o.nodeId, window: o.window, type: ws[o.window].type, at: at, oneFrame: o.oneFrame === true, m: m }
        result = null
        if (!Tracker.start({ path: m.path, from: m.from, to: m.to, at: at, direction: o.direction || "forward", oneFrame: o.oneFrame === true,
                             region: WT.outline(w), centre: [w.pan / 100, 1 - w.tilt / 100],
                             pan: o.pan !== false, tilt: o.tilt !== false, zoom: o.zoom !== false, rotate: o.rotate !== false }))
            return no("busy", "A window is being tracked already.")
        job = j
        return { started: true }
    }

    Connections {
        target: Tracker
        function onFinished(r) { if (task.job) task.finish(r) }
    }
    function finish(r) {
        var j = job, s = r.samples || []
        job = null
        var out = write(j, r, s)
        out.oneFrame = j.oneFrame
        result = out
        done(out)
    }
    function write(j, r, s) {
        if (r.error) return { ok: false, code: "engine_error", message: r.error }
        if (s.length < 2)
            return { ok: false, code: "engine_error", message: r.lost && r.lost.length ? "The window was lost at once: nothing in it could be followed to the next frame."
                                                     : r.stopped ? "Stopped." : "There is no more frame of the clip in this direction." }
        if (store) store.flush()
        var n = node(j.clipId, j.nodeId), ws = n && n.params ? n.params.windows || [] : []
        if (!n || n.locked || !ws[j.window] || ws[j.window].type !== j.type || timelinePanel.lockedClipIds.has(j.clipId))
            return { ok: false, code: "conflict", message: "The window was changed meanwhile: the track was thrown away." }
        var name = ws[j.window].name || "window"
        put(j.clipId, j.nodeId, j.window, WT.merge(ws[j.window].track, s, j.at), "Track " + name)
        var shown = function(t) { return j.m.start + (t - j.m.from) / j.m.speed }      // media -> timeline
        var lost = (r.lost || []).map(shown)
        return { ok: true, message: lost.length ? "Lost at " + lost.map(function(t) { return t.toFixed(2) }).join(" and ") + " s: move the window there and track on, or track it from the other side."
                                                : r.stopped ? "Stopped." : "",
                 from: shown(s[0].t), to: shown(s[s.length - 1].t), frames: s.length, lost: lost, clipId: j.clipId, nodeId: j.nodeId, window: j.window }
    }
    // track null = removed
    function put(clipId, nodeId, window, track, label) {
        var g = JSON.parse(JSON.stringify(timelinePanel.clipGrade(clipId)))
        var w = g.nodes.filter(function(n) { return n.id === nodeId })[0].params.windows[window]
        if (track) w.track = track
        else delete w.track
        timelinePanel.setClipGrade(clipId, g, label)
        if (store) store.bump()
    }
    function clear(clipId, nodeId, window) {
        if (store) store.flush()
        var n = node(clipId, nodeId), w = n && n.params && n.params.windows ? n.params.windows[window] : null
        if (!w || !w.track || n.locked || timelinePanel.lockedClipIds.has(clipId)) return false
        put(clipId, nodeId, window, null, "Clear track of " + (w.name || "window"))
        return true
    }

    // for the AI tool: {working: true, progress} | an error | the result, once
    function answer() {
        if (job) return { working: true, progress: Tracker.progress }
        var r = result
        result = null
        if (!r) return no("not_found", "Nothing was started.")
        if (!r.ok) return no(r.code, r.message)
        var o = { clipId: r.clipId, nodeId: r.nodeId, window: r.window, from_s: r.from, to_s: r.to, frames: r.frames }
        if (r.lost.length) { o.lost_s = r.lost; o.note = r.message }
        return o
    }
}
