import QtQuick
import VideoEditor 1.0
import "../colour"

// The work on the objects of the recordings (ObjectStore.qml): the clicks, the fine edges and one
// tracking are MaskTask's; here is which parts are still to be tracked, one after the other.
// "clip" is the path of a file here and "node" the id of an object.
MaskTask {
    id: task
    timelinePanel: panel
    onwards: function(w) { return start(w.clip, w.node, last ? last.from : 0, last ? last.to : 0, w.t, w.direction) }
    QtObject {
        id: panel
        function clipMedia(file) { return file ? { itemPath: file } : null }
        function isClipLocked(file) { return false }
    }

    property var chain: null                // {path, id, from, to, t, direction, frame, tried, ...} while it runs
    property var last: null                 // the one before
    property int done: 0                    // counts the ends
    readonly property bool working: chain !== null || tracking || refining
    function busyWith(path, id) { return chain !== null && chain.path === path && chain.id === id || edgeJob !== null && edgeJob.clip === path && edgeJob.node === id }

    // The next part to do: {at, mask, direction, from, to, key}, or null (redo: from a corrected picture). A clicked picture in a
    // part that is missing comes first (the one next to the playhead), else it goes on from a
    // finished part beside it.
    function nextStep(c) {
        var o = store.object(c.path, c.id), f = c.frame
        if (!o) return null
        if (c.redo) return c.tried.has("redo") ? null : { key: "redo", at: c.redo.t, mask: ObjectMask.maskAt([c.redo.file], c.redo.t), direction: c.direction, from: Math.min(c.from, c.redo.t), to: c.to }
        var fwd = c.direction !== "reverse", back = c.direction !== "forward", tracks = store.tracks(o), ranges = store.ranges(o)
        var shots = mask(c.path, c.id).shots.filter(function(s) { return ObjectMask.has(s.file) })
        function away(g) { return Math.max(0, g.from - c.t, c.t - g.to) }
        // the last mask with something in it (it may have been out of sight for a moment there)
        function seen(x, step) {
            for (var y = x; Math.abs(y - x) < 2.9 && y >= 0; y += step) {
                var n = ObjectMask.maskAt(tracks, y)
                if (n === "") return null
                if (ObjectMask.extent(n).share > 0) return { at: Number(n.split("#").pop()) / 1e6, mask: n }
            }
            return null
        }
        var gaps = store.missing(o, c.from, c.to, f).filter(function(g) { return (back || g.to > c.t + f * 0.6) && (fwd || g.from < c.t - f * 0.6) })
                        .sort(function(a, b) { return away(a) - away(b) })
        for (var i = 0; i < gaps.length; i++) {
            var g = gaps[i]
            var s = shots.filter(function(x) { return x.t > g.from - f * 0.5 && x.t < g.to && !c.tried.has("click " + x.t) })
                         .sort(function(a, b) { return Math.abs(a.t - c.t) - Math.abs(b.t - c.t) })[0]
            if (s) return { key: "click " + s.t, at: s.t, mask: ObjectMask.maskAt([s.file], s.t), direction: c.direction, from: Math.min(g.from, s.t), to: g.to }
            if (fwd && !c.tried.has("after " + g.from) && ranges.some(function(r) { return Math.abs(r.to - g.from) < f * 0.6 })) {
                var a = seen(g.from - f * 0.5, -f)
                if (a) return { key: "after " + g.from, at: a.at, mask: a.mask, direction: "forward", from: a.at, to: g.to }
            }
            if (back && !c.tried.has("before " + g.to) && ranges.some(function(r) { return Math.abs(r.from - g.to) < f * 0.6 })) {
                var b = seen(g.to + f * 0.5, f)
                if (b) return { key: "before " + g.to, at: b.at, mask: b.mask, direction: "reverse", from: g.from, to: b.at + f * 0.5 }
            }
        }
        return null
    }
    // Tracks what is missing of from..to (s of the file), beginning at t. "" = started, else why not
    function start(path, id, from, to, t, direction, again) {
        if (chain || tracking) return "An object is being tracked already."
        if (!model) return "Download a model first (Models...)."
        if (refining) return "The edges are being refined: wait for that or stop it first."
        if (ObjectMask.asked.length) return "The mask is still being made: wait for it first."
        if (!active(path, id)) return "Click the object first."
        var c = { path: path, id: id, from: from, to: to, t: Math.max(from, Math.min(to, t)), direction: direction || "both", frame: frame, tried: new Set(), notes: [], frames: 0, begun: Date.now(), model: model }
        if (again) c.redo = corrected(path, id, t)
        if (again && !c.redo) return "Correct this picture first: click what is missing or too much."
        if (!again && !store.missing(store.object(path, id), from, to, frame).length) return "Everything in this part is tracked already."
        if (!nextStep(c)) return "Nothing leads into what is missing there: go to a picture of that part where the object is seen and click it."
        last = chain = c
        chained = true
        store.joined = "track " + c.begun
        var why = go()
        if (why) { chain = null; chained = false; store.joined = "" }
        return why
    }
    // The click mask of this picture when it was made after the picture had been tracked, else null.
    // Only from such a one is a finished part tracked once more, when the user asks for it.
    function corrected(path, id, t) {
        var s = shotAt(path, id, t)
        if (!s || !ObjectMask.has(s.file)) return null
        var l = mask(path, id).layers, i = l.findIndex(function(x) { return x.file === s.file })
        return l.some(function(x, k) { return k < i && x.t === undefined && ObjectMask.maskAt([x.file], s.t) !== "" }) ? s : null
    }
    function go() {
        var c = chain, s = nextStep(c)
        if (!s) return "-"
        c.tried.add(s.key)
        c.step = s
        var why = MaskTracker.start({ model: c.model.modelId, path: c.path, from: s.from, to: s.to, at: s.at, mask: s.mask, direction: s.direction,
                                      marks: mask(c.path, c.id).shots.filter(function(o) { return !near(o.t, s.at) && o.t >= s.from && o.t < s.to })
                                                                     .map(function(o) { return { t: o.t, mask: ObjectMask.maskAt([o.file], o.t) } }) })
        if (why) return why
        store.pending = { media: c.path, id: c.id, file: MaskTracker.file() }
        trackNote = ""
        trackProblem = null
        warning = null
        job = { clip: c.path, node: c.id, t: c.t, direction: c.direction }
        return ""
    }
    onTrackDone: function(r) {
        var c = chain
        if (!c) return
        store.pending = null
        var o = store.object(c.path, c.id), s = c.step
        c.frames += r.frames
        if (o && !r.stopped && !r.error && !r.lost.length && s.direction !== "reverse") {
            // it went on to the last picture: the sound, or what the file says of its length, may be longer
            var reach = store.ranges(o).filter(function(x) { return x.from <= s.at + c.frame && x.to > s.at }).pop()
            var got = reach ? reach.to : s.at + c.frame
            if (s.to - got > c.frame * 0.6 && s.to - got < 2) store.change(c.path, c.id, { end: got })
        }
        if (r.ok && r.message !== "") c.notes.push(r.message)
        if (r.error) c.broken = true
        var why = r.stopped || r.error || !o ? r.message || "Stopped." : go()
        if (why) end(why === "-" ? "" : why)
    }
    function end(why) {
        var c = chain
        if (why && c.notes.indexOf(why) < 0) c.notes.push(why)
        chain = null
        chained = false
        store.joined = ""
        onceEnds()
        trackNote = c.notes.join("\n")
        learn(c)
        done++
        if (active(c.path, c.id) && mask(c.path, c.id).fine) refine(c.path, c.id)
    }
    function stop() { MaskTracker.stop(); MaskEdges.stop() }
    // Another project, or the end of the program: what runs belongs to the old one. (store.pending stays in
    // its file: the masks made so far are taken when it is opened again.)
    function closeProject() {
        if (tracking) MaskTracker.stop()
        if (refining) MaskEdges.stop()
        job = edgeJob = edgeNext = chain = last = warning = trackProblem = null
        chained = false
        store.joined = trackNote = edgeNote = ""
        onceEnds()
    }

    // ---- how long it takes: as long as the last time with this model on this device
    property int learned: 0
    function speedKey(m) { return "objects/msPerFrame/" + m.modelId + "/" + String(m.device).replace(/[^A-Za-z0-9]+/g, "_") }
    function learn(c) {
        if (c.frames < 10 || c.broken) return
        Backend.setSetting(speedKey(c.model), Math.round((Date.now() - c.begun) / c.frames))
        learned++
    }
    readonly property real msPerFrame: { learned; return model ? Number(Backend.getSetting(speedKey(model), 0)) || 0 : 0 }
}
