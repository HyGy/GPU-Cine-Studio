import QtQuick
import VideoEditor 1.0

// The AI tools of the object mask (add_mask_point, track_object_mask, set_object_mask), for
// StudioCommands.qml: what the Object Mask palette does, for any clip. `mask` is the palette's own
// MaskTask, so the user sees everything there.
QtObject {
    id: root
    property var mask: null             // MaskTask
    property var media: null            // function(clipId): WindowTrackTask.media()
    property var timelinePanel: null

    property var clicked: null          // {clip, node, t, shown} of the last add_mask_point
    property var last: null             // {ok, message, frames, clip, node} of the last tracking

    function no(code, message) { return { error: { code: code, message: message } } }
    function refuse(why) {
        return no(/locked/.test(why) ? (/track/.test(why) ? "track_locked" : "conflict") : /already|still being|is being|are being/.test(why) ? "busy" : "invalid_argument", why)
    }
    // {m, t (media), s (timeline)} of a call, or an error
    function place(o) {
        if (!mask) return no("busy", "The timeline is still loading, try again.")
        var m = media(o.clipId)
        if (m.why) return no("invalid_argument", m.why.replace("cannot be tracked", "cannot have an object mask"))
        var n = mask.store.gradeNode(o.clipId, o.nodeId)
        if (!n) return no("not_found", "The clip has no node " + o.nodeId + " (get_clip shows its grade; set_clip_grade makes one).")
        if (n.type !== "corrector") return no("invalid_argument", "Only a corrector node can have an object mask.")
        var end = m.start + (m.to - m.from) / m.speed, now = timelinePanel.timelineEngine.position / 1000
        var s = o.time_s !== undefined ? o.time_s : now >= m.start && now < end ? now : m.start
        if (s < m.start - 0.0005 || s >= end) return no("invalid_argument", "time_s is not in the clip: " + m.start + " - " + end + ".")
        // the frame that is shown there, as the palette counts it
        var f = mask.frame
        return { m: m, s: s, t: m.from + Math.max(0, Math.floor((s - m.start) * m.speed / f + 0.05)) * f }
    }
    function shown(m, t) { return Math.round((m.start + (t - m.from) / m.speed) * 1000) / 1000 }

    function point(o) {
        var p = place(o)
        if (p.error) return p
        var why = o.remove !== undefined ? remove(o) : mask.addPoint(o.clipId, o.nodeId, p.t, o.x, o.y, o.add !== false)
        if (why) return refuse(why)
        clicked = { clip: o.clipId, node: o.nodeId, t: p.t, s: p.s }
        return { started: true }
    }
    function remove(o) {
        var m = mask.mask(o.clipId, o.nodeId)
        return m.points[o.remove] ? mask.removePoint(o.clipId, o.nodeId, o.remove) : "There is no point " + o.remove + ": the mask has " + m.points.length + "."
    }
    function pointResult() {
        var c = clicked
        if (!c) return no("not_found", "Nothing was started.")
        if (mask.busy(c.clip, c.node, c.t)) return { working: true }
        clicked = null
        var s = mask.shotAt(c.clip, c.node, c.t)
        if (s && s.error) return no("engine_error", s.error)
        var o = state(c.clip, c.node), found = ObjectMask.extent(mask.nameAt(c.clip, c.node, c.t))
        o.time_s = c.s
        if (found.share !== undefined) o.found = found
        if (s && s.note) o.note = "It " + s.note
        return o
    }

    function track(o) {
        if (o.action === "stop") {
            if (!mask || !mask.tracking && !mask.refining) return no("conflict", "Nothing is running.")
            MaskTracker.stop(); MaskEdges.stop()
            return { started: true }
        }
        if (o.action === "status") return !mask || !mask.tracking && !mask.refining && !last ? no("not_found", "Nothing is running.") : { started: true }
        var p = place(o)
        if (p.error) return p
        last = null
        var why = o.action === "edges" ? mask.refine(o.clipId, o.nodeId) : mask.track(o.clipId, o.nodeId, p.m, p.t, o.direction || "both", true)
        if (why) return refuse(why)
        if (o.action === "edges") last = { ok: true, message: mask.refining ? "" : "Every frame has its fine edges (or fine is off).", frames: 0, clip: o.clipId, node: o.nodeId }
        return { started: true }
    }
    // also what a finished tracking changes in the grade: then it is the assistant's undo step
    function trackResult() {
        var r = mask.takeHeld()
        if (r) last = r
        if (mask.tracking) return { working: true, stage: "tracking", progress: MaskTracker.progress, left_s: Math.round(MaskTracker.secondsLeft) }
        if (mask.refining) return { working: true, stage: "edges", progress: MaskEdges.progress, left_s: Math.round(MaskEdges.secondsLeft) }
        if (!last) return no("not_found", "Nothing was started.")
        r = last                        // (kept: who asks later gets it too)
        if (!r.ok) return no("engine_error", r.message)
        var o = state(r.clip, r.node)
        o.frames = r.frames
        if (r.message || mask.edgeNote) o.note = r.message || mask.edgeNote
        return o
    }

    function set(o) {
        var p = place(o)
        if (p.error) return p
        var why = ""
        if (o.clear) why = mask.active(o.clipId, o.nodeId) ? mask.clear(o.clipId, o.nodeId) : "The node has no object mask."
        else {
            var c = {}, any = false
            ;["grow", "soft", "invert", "fine"].forEach(function(k) { if (o[k] !== undefined) { c[k] = o[k]; any = true } })
            if (any && !mask.active(o.clipId, o.nodeId)) why = "The node has no object mask: make one with add_mask_point."
            else if (c.fine && !mask.edgeModel) why = "Fine edges need the model vitmatte-small: the user has to download it (manage_ai_model asks for it)."
            else if (any) {
                why = mask.put(o.clipId, o.nodeId, c, "Adjust object mask")
                if (!why && c.fine) mask.refine(o.clipId, o.nodeId)
            }
        }
        return why ? refuse(why) : state(o.clipId, o.nodeId)
    }

    function state(clip, node) {
        var m = mask.mask(clip, node), at = media(clip)
        var o = { clipId: clip, nodeId: node, grow: m.grow, soft: m.soft, invert: m.invert, fine: m.fine,
                  points: m.points.map(function(p, i) { return { index: i, time_s: shown(at, p.t), x: p.x, y: p.y, add: p.add } }),
                  masked: ObjectMask.ranges(mask.files(clip, node)).filter(function(r) { return r.to > at.from && r.from < at.to })
                                    .map(function(r) { return { from_s: shown(at, Math.max(at.from, r.from)), to_s: shown(at, Math.min(at.to, r.to)) } }) }
        if (mask.model) o.model = mask.model.modelId
        if (m.fine && mask.rough(clip, node).length) o.edgesMissing = true
        return o
    }
}
