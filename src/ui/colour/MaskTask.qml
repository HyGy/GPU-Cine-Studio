import QtQuick
import VideoEditor 1.0

// The object masks of the Object Mask palette. A node's mask is in the clip's grade (saved,
// undone, copied and split with it): params.objectMask = {
//   points: [{t, x, y, add, base}]   the clicks: t = media time, x, y 0..1 in the clip's picture.
//       base: the name of the tracked mask that a click corrects ("" = the clicks find the object)
//   layers: [{file, t} | {file}]     files below the project (src/core/ml/MaskStore.h): the mask of a
//       clicked frame, or a track. A later one counts before an earlier one.
//       fine: the same mask with fine edges (MaskEdges), made after it; it counts while fine is on
//   grow, soft, invert, fine, model, media (the file name of the media it was made on) }
// The files are made by ObjectMask (clicks) and MaskTracker. A click is in the grade at once, with
// the name its file will have: undo and redo need not wait for the model, and a file that is
// missing (undone before it was made) is made again when its frame is looked at.
Item {
    id: root
    property int notes: 0
    readonly property int revision: notes + (store ? store.revision : 0)
    property var states: new Map()                // file -> {look, error, note, ms}: how the model's work went
    property var store: null                      // ColourStaticStore: how the grade is changed
    property var timelinePanel: null
    property real frame: 0.04                     // one picture of the timeline, in media time
    // For ObjectTask.qml, whose masks belong to a recording: `clip` is then the path of the file, `node` the object.
    property bool ofFiles: false
    property var other: null                      // the other MaskTask: both use the same model and the same trackers
    property bool chained: false                  // more parts are tracked after this one: the edges come after the last
    property var onwards: null                    // function(warning): how a tracking that broke off goes on

    // ---- the model: chosen here, downloaded and managed in Settings > AI > Models
    readonly property var models: AiModels.models.filter(function(m) { return m.info.task === "object-mask" && m.state === "ready" })
    property string wanted: String(Backend.getSetting("colour/maskModel", ""))
    // the chosen one; without a choice the last one that fits (the list goes from fast to accurate)
    readonly property var model: models.find(function(m) { return m.modelId === wanted }) || models.filter(function(m) { return !m.half.advised || m.half.uses === "half" }).pop() || models[models.length - 1] || null
    readonly property bool modelReady: model !== null
    // While the palette is open the model stays loaded, so the first click need not wait for it.
    property bool open: false
    readonly property string prepared: open && model ? model.modelId : ""
    onPreparedChanged: ObjectMask.prepare(prepared || (other ? other.prepared : ""))
    onOpenChanged: if (open) wanted = String(Backend.getSetting("colour/maskModel", ""))      // (perhaps chosen at the other place)
    // what can be chosen: a model with its original and its faster version both there is there twice
    readonly property var versions: {
        var out = []
        models.forEach(function(m) {
            var h = m.half, both = h.made === true && h.original === true && m.device !== "cpu" && !AiModels.cpuMode
            if (both) out.push({ model: m, half: true, name: m.info.name + " (faster version)" })
            out.push({ model: m, half: !both && h.uses === "half", name: m.info.name + (both ? " (original)" : h.uses === "half" ? " (faster version)" : "") })
        })
        return out
    }
    readonly property int version: versions.findIndex(function(v) { return v.model === model && v.half === (model.half.uses === "half") })
    function choose(v) {
        wanted = v.model.modelId; Backend.setSetting("colour/maskModel", wanted)
        if (v.model.half.made && v.half !== (v.model.half.uses === "half")) AiModels.useHalf(wanted, v.half)
    }

    // ---- the mask of a node, with shots: the clicked frames [{t, file, look, error, note, ms}]
    readonly property var none: ({ points: [], layers: [], shots: [], grow: 0, soft: 0, invert: false, fine: false })
    function saved(clip, node) { return store && clip && node ? store.objectMask(clip, node) : null }
    function mask(clip, node) {
        var m = Object.assign({}, none, saved(clip, node) || {}), last = new Map()
        m.layers.forEach(function(l) { if (l.t !== undefined) last.set(l.t, l.file) })
        m.shots = Array.from(last, function(e) { return Object.assign({ t: e[0], file: e[1], look: 0, error: "", note: "", ms: 0 }, states.get(e[1])) })
        return m
    }
    function active(clip, node) { var m = saved(clip, node); return !!m && (m.points.length > 0 || m.layers.length > 0) }
    function near(a, b) { return Math.abs(a - b) < frame * 0.55 }
    function shotAt(clip, node, t) { return mask(clip, node).shots.find(function(s) { return near(s.t, t) }) || null }
    function pointsAt(clip, node, t) {            // [index, point] of this frame
        var out = []
        mask(clip, node).points.forEach(function(p, i) { if (near(p.t, t)) out.push({ index: i, point: p }) })
        return out
    }
    function files(clip, node) { return mask(clip, node).layers.map(function(l) { return l.file }) }
    // what the picture shows: with the fine ones
    function shownFiles(clip, node) {
        var m = mask(clip, node), out = []
        m.layers.forEach(function(l) { out.push(l.file); if (m.fine && l.fine) out.push(l.fine) })
        return out
    }
    function mediaOf(clip) { var m = timelinePanel ? timelinePanel.clipMedia(clip) : null; return m ? m.itemPath : "" }

    // Writes changes to a node's mask: one undo step. "" or why it cannot be changed. later: a slider
    // that is still moving
    function put(clip, node, changes, label, later) {
        if (timelinePanel.isClipLocked(clip)) return "The clip is on a locked track."
        var n = store.gradeNode(clip, node)
        if (!n) return "Select a node."
        if (n.locked) return "The node is locked."
        var m = Object.assign({}, mask(clip, node), changes)
        delete m.shots
        if (m.fine) m.layers = m.layers.map(function(l) { return l.fine ? l : Object.assign({}, l, { fine: ObjectMask.newFile(mediaOf(clip)) }) })
        m.media = mediaOf(clip).split("/").pop()
        store.stage(clip, node, { objectMask: m.points.length || m.layers.length ? m : null }, label, !later)
        return ""
    }
    function set(clip, node, name, value, later) { var o = {}; o[name] = value; return active(clip, node) ? put(clip, node, o, "Adjust object mask", later) : "" }
    function clear(clip, node) {
        if (!active(clip, node)) return ""
        mask(clip, node).shots.forEach(function(s) { ObjectMask.cancel(shotKey(clip, node, s.t)) })
        return put(clip, node, { points: [], layers: [] }, "Clear object mask")
    }
    // The clicks of the frame at t are others now: its mask gets a new file. The one before stays
    // below it until then, so the picture does not lose its mask meanwhile.
    function change(clip, node, t, points, label) {
        var m = mask(clip, node), here = points.filter(function(p) { return near(p.t, t) })
        var old = m.shots.filter(function(s) { return near(s.t, t) }), out = { points: points }
        out.layers = m.layers.filter(function(l) { return l.t === undefined || !near(l.t, t) })
        ObjectMask.cancel(shotKey(clip, node, t))
        if (!here.length || !here[0].base && !here.some(function(p) { return p.add })) {     // nothing left to find
            out.points = points.filter(function(p) { return !near(p.t, t) })
            return put(clip, node, out, label)
        }
        if (old.length) {
            var was = ObjectMask.has(old[0].file) ? old[0].file : (m.layers.filter(function(l) { return l.t === old[0].t && ObjectMask.has(l.file) }).pop() || {}).file
            if (was) out.layers = out.layers.concat([{ file: was, t: old[0].t }])
        }
        out.layers = out.layers.concat([{ file: ObjectMask.newFile(mediaOf(clip)), t: t }])
        if (model) out.model = model.modelId
        var why = put(clip, node, out, label)
        if (!why) find(clip, node, t)
        return why
    }
    // x, y: 0..1 in the clip's picture; t: seconds in the media. "" = done, else why not
    function addPoint(clip, node, t, x, y, add) {
        var s = shotAt(clip, node, t), at = s ? s.t : t
        if (tracking || MaskTracker.running) return "The object is being tracked: stop that first."
        if (!model) return "Download a model first (Models...)."
        // More clicks are welcome while the model works; only the same place again is not a new one.
        if (busy(clip, node, t) && pointsAt(clip, node, t).some(function(h) { return h.point.add === add && Math.hypot(h.point.x - x, (h.point.y - y) * 0.56) < 0.01 }))
            return "The model is already working on this click."
        var here = pointsAt(clip, node, t), base = here.length ? here[0].point.base || "" : s ? "" : ObjectMask.maskAt(files(clip, node), t)
        if (!add && !base && !here.some(function(h) { return h.point.add })) return "First click the object itself (+), then what does not belong to it."
        return change(clip, node, at, mask(clip, node).points.concat([{ t: at, x: x, y: y, add: add, base: base }]), add ? "Add mask point" : "Add mask point (take away)")
    }
    function removePoint(clip, node, i) {
        if (tracking) return "The object is being tracked: stop that first."
        var p = mask(clip, node).points.slice(), t = p.splice(i, 1)[0].t
        return change(clip, node, t, p, "Remove mask point")
    }

    // ---- the model's work
    function shotKey(clip, node, t) { return clip + "\n" + node + "\n" + t }
    function setState(file, o) {
        var old = states.get(file)
        if (old && old.look) ObjectMask.drop(old.look)
        states.set(file, Object.assign({ look: 0, error: "", note: "", ms: 0 }, o))
        notes++
    }
    function find(clip, node, t) {
        var s = shotAt(clip, node, t), here = pointsAt(clip, node, t).map(function(h) { return h.point }), path = mediaOf(clip)
        if (!s || !here.length || !model || !path) return
        setState(s.file, {})
        ObjectMask.find(shotKey(clip, node, s.t), model.modelId, path, s.t, here, here[0].base || "", s.file, frame)
    }
    // A file that is missing: undone before the model was ready, or deleted.
    property var shown: ({ clip: "", node: "", t: 0 })          // what the palette shows
    readonly property bool missing: {
        var s = open && !tracking && modelReady ? (revision, shotAt(shown.clip, shown.node, shown.t)) : null
        return !!s && !s.error && !ObjectMask.has(s.file) && !busy(shown.clip, shown.node, shown.t)
    }
    onMissingChanged: if (missing) Qt.callLater(function() { if (root.missing) root.find(root.shown.clip, root.shown.node, root.shown.t) })
    // the name of the mask that counts at this time: the grade's rule, but a click that is being
    // worked on already shows its first look
    function nameAt(clip, node, t) {
        var s = shotAt(clip, node, t)
        return s && s.look ? String(s.look) : ObjectMask.maskAt(files(clip, node), t)
    }
    function shownAt(clip, node, t) {
        var s = shotAt(clip, node, t)
        return s && s.look ? String(s.look) : ObjectMask.maskAt(shownFiles(clip, node), t)
    }
    function trackedAt(clip, node, t) { return shotAt(clip, node, t) ? "" : ObjectMask.maskAt(files(clip, node), t) }

    // ---- fine edges: a second model goes along the edge of every finished mask
    readonly property var edgeModel: AiModels.models.find(function(m) { return m.info.task === "mask-edges" && m.state === "ready" }) || null
    property var edgeJob: null                    // {clip, node} while it runs
    property var edgeNext: null                   // {clip, node}: asked for meanwhile
    property string edgeNote: ""                  // how the last one ended, when not well
    readonly property bool refining: edgeJob !== null
    // the layers that count and have no fine edges yet, or not all
    function rough(clip, node) {
        var m = mask(clip, node)
        if (!m.fine) return []
        return m.layers.filter(function(l, i) {
            var covered = l.t !== undefined && m.layers.some(function(o, k) { return k > i && o.t !== undefined && near(o.t, l.t) && ObjectMask.has(o.file) })
            return !covered && (l.fine ? MaskEdges.missing(l.file, l.fine) > 0 : ObjectMask.has(l.file))
        })
    }
    function setFine(clip, node, on) {
        if (!active(clip, node)) return ""
        if (on && !edgeModel) return "Fine edges need a model of their own: download ViTMatte (Models...)."
        var why = put(clip, node, { fine: on }, on ? "Fine mask edges" : "Fine mask edges off")
        if (!why && on) refine(clip, node)
        return why
    }
    // Goes on with whatever is missing. "" = started or waiting, else why not
    function refine(clip, node) {
        if (refining) { edgeNext = { clip: clip, node: node }; return "" }
        if (tracking) return "The object is being tracked: the edges come after that."
        if (!edgeModel) return "Fine edges need a model of their own: download ViTMatte (Models...)."
        var list = rough(clip, node), path = mediaOf(clip)
        if (!list.length || !path) return ""
        // a file never changes: one that was not finished is made again under a new name
        var half = list.filter(function(l) { return l.fine && ObjectMask.has(l.fine) }), names = new Map()
        if (half.length) {
            half.forEach(function(l) { names.set(l.file, ObjectMask.newFile(path)) })
            var why = put(clip, node, { layers: mask(clip, node).layers.map(function(l) { return names.has(l.file) ? Object.assign({}, l, { fine: names.get(l.file) }) : l }) }, "Fine mask edges")
            if (why) return why
        }
        why = MaskEdges.start(edgeModel.modelId, path, list.map(function(l) { return { file: l.file, into: names.get(l.file) || l.fine, before: names.has(l.file) ? l.fine : "" } }))
        if (why) return why
        edgeNote = ""
        edgeJob = { clip: clip, node: node }
        return ""
    }
    Connections {
        target: MaskEdges
        function onFinished(r) {
            var next = root.edgeNext, j = root.edgeJob
            if (!j) return                         // (the other one's)
            root.edgeJob = null
            root.onceEnds()
            root.edgeNext = null
            root.edgeNote = r.error ? r.error : r.stopped ? "Stopped: the rest has the edges it had." : r.note ? "It " + r.note : ""
            root.notes++
            if (r.error) root.warning = { clip: j.clip, node: j.node, text: r.error, edges: true }
            if (r.files.length) root.store.refresher.request()
            if (r.stopped || r.error) return
            if (next) root.refine(next.clip, next.node)
        }
    }

    // ---- following the object through the clip
    // From where: {at, mask, direction, backAt, backMask} or {why}. A clicked frame at the playhead
    // starts there. Otherwise the playhead need not be on a mask: the nearest frame that was corrected
    // after it had been tracked, else the ends of the nearest masked part (what it has stays, only
    // the rest is made). Is nothing missing in this direction, everything is made again from here.
    function startOf(clip, node, media, t, direction) {
        var m = mask(clip, node), list = files(clip, node), s = shotAt(clip, node, t)
        if (s) return nameAt(clip, node, t) ? { at: s.t, mask: nameAt(clip, node, t), direction: direction } : { why: s.error || "The mask of this frame is missing: click the object again." }
        t = Math.max(media.from, Math.min(media.to - 0.001, t))
        var fwd = direction !== "reverse", back = direction !== "forward"
        function far(x) { return Math.abs(x.t - t) }
        var fixed = m.layers.filter(function(l, i) {
            return l.t !== undefined && l.t >= media.from - 0.001 && l.t < media.to && ObjectMask.has(l.file)
                && m.layers.some(function(o, k) { return k < i && o.t === undefined && ObjectMask.maskAt([o.file], l.t) !== "" })
        }).sort(function(a, b) { return far(a) - far(b) || m.layers.indexOf(b) - m.layers.indexOf(a) })[0]
        if (fixed) return { at: fixed.t, mask: ObjectMask.maskAt([fixed.file], fixed.t), direction: direction }
        var part = ObjectMask.ranges(list).filter(function(r) { return r.to > media.from + 0.001 && r.from < media.to - 0.001 })
                                          .map(function(r) { return { from: Math.max(media.from, r.from), to: Math.min(media.to, r.to) } })
                                          .sort(function(a, b) { return away(a) - away(b) })[0]
        function away(r) { return Math.max(0, r.from - t, t - r.to) }
        if (!part) return { why: "There is no mask in this part of the media: click the object first." }
        fwd = fwd && part.to < media.to - frame * 0.6
        back = back && part.from > media.from + frame * 0.6
        if (!fwd && !back) {
            var here = nameAt(clip, node, t)
            return here ? { at: t, mask: here, direction: direction } : { why: "Everything in this direction is tracked already." }
        }
        // the very frames at the ends. Masks with nothing in them: the object was not seen there. For
        // 3 s: it was given up as lost; for less, it had stopped before that: on from where it was seen
        function end(x, step) {
            for (var y = x; Math.abs(y - x) < 2.9 && y >= part.from - 0.001 && y < part.to; y += step) {
                var n = ObjectMask.maskAt(list, y)
                if (n !== "" && ObjectMask.extent(n).share > 0) return { at: Number(n.split("#").pop()) / 1e6, mask: n }
            }
            return null
        }
        var a = back ? end(part.from, frame) : null, b = fwd ? end(part.to - 0.002, -frame) : null
        if (!a && !b) return { why: "The object is not seen any more where the tracked part ends: click it where it is there again." }
        if (!b) return { at: a.at, mask: a.mask, direction: "reverse" }
        if (!a) return { at: b.at, mask: b.mask, direction: "forward" }
        return { at: b.at, mask: b.mask, direction: "both", backAt: a.at, backMask: a.mask }
    }
    property var job: null                        // {clip, node} while it runs
    readonly property bool tracking: job !== null
    property string trackNote: ""                 // how the last one ended
    property var trackProblem: null               // {clip, node, text}: it broke off; said until the next one
    property string once: ""                      // the model that runs on another GPU for this one tracking
    function onceEnds() { if (once) AiModels.useGpuOnce(once, ""); once = "" }
    // What broke off goes on, on another GPU when one is given ("" = on the usual one)
    function goOn(o, media, gpu) {
        var m = o.edges ? edgeModel : model
        if (gpu && m) { once = m.modelId; AiModels.useGpuOnce(once, gpu) }
        var why = o.edges ? refine(o.clip, o.node) : onwards ? onwards(o) : track(o.clip, o.node, media, o.t, o.direction)
        if (why || o.edges && !refining) onceEnds()
        if (!why) warning = null
        return why
    }
    // {clip, node, text, edges, t, direction}: work that broke off by itself, for MaskWarning.qml;
    // null = nothing, or the user has seen it
    property var warning: null
    signal trackDone(var r)                       // {ok, message, frames}
    // media: WindowTrackTask.media(); direction forward | reverse | both. "" = started, else why not
    // held: the grade is changed by takeHeld() (an AI tool, whose undo step it is), not when it ends
    function track(clip, node, media, t, direction, held) {
        if (tracking) return "An object is being tracked already."
        if (media.why) return media.why
        if (!model) return "Download a model first (Models...)."
        if (refining) return "The edges are being refined: wait for that or stop it first."
        if (ObjectMask.asked.length) return "The mask is still being made: wait for it first."
        if (timelinePanel.isClipLocked(clip)) return "The clip is on a locked track."
        if ((store.gradeNode(clip, node) || {}).locked) return "The node is locked."
        if (!active(clip, node)) return "Click the object first."
        var begin = startOf(clip, node, media, t, direction)
        if (begin.why) return begin.why
        var why = MaskTracker.start(Object.assign({ model: model.modelId, path: media.path, from: media.from, to: media.to,
                                      marks: mask(clip, node).shots.filter(function(o) { return !near(o.t, begin.at) })
                                                             .map(function(o) { return { t: o.t, mask: ObjectMask.maskAt([o.file], o.t) } }) }, begin))
        if (why) return why
        trackNote = ""
        trackProblem = null
        warning = null
        job = { clip: clip, node: node, t: t, direction: direction, start: media.start, from: media.from, speed: media.speed, held: held === true }
        return ""
    }
    property var ended: null                      // {r, j} of a held one, until takeHeld()
    function takeHeld() {
        var e = ended
        ended = null
        if (!e) return null
        job = null
        return trackEnded(e.r, e.j)
    }
    Connections {
        target: MaskTracker
        function onFinished(r) {
            var j = root.job
            if (!j) return
            if (j.held) { root.ended = { r: r, j: j }; return }
            root.job = null
            if (!root.chained) root.onceEnds()
            root.trackEnded(r, j)
        }
    }
    function trackEnded(r, j) {
        var ok = r.file !== "" && root.active(j.clip, j.node), why = ""
        if (ok) {
            // an older track goes when the new one reaches over all of it
            var over = ObjectMask.ranges([r.file])
            var rest = root.mask(j.clip, j.node).layers.filter(function(l) {
                return l.t !== undefined || !ObjectMask.ranges([l.file]).every(function(p) { return over.some(function(o) { return o.from <= p.from + 0.001 && o.to >= p.to - 0.001 }) })
            })
            why = root.put(j.clip, j.node, { layers: rest.concat([{ file: r.file }]) }, "Track object mask")
            ok = why === ""
        }
        if (ok && !root.chained && root.mask(j.clip, j.node).fine) root.refine(j.clip, j.node)
        var lost = r.lost.map(function(t) { return (j.start + (t - j.from) / j.speed).toFixed(2) }).join(" and ")
        root.trackNote = r.error ? r.error : why ? why : lost ? "The object is not seen any more from " + lost + " s. If it is there again later, click it there and track on."
            : r.stopped ? "Stopped." : !ok ? "There is no more frame of the clip in this direction." : r.note ? "It " + r.note : ""
        if (r.error) {
            root.trackProblem = { clip: j.clip, node: j.node, text: r.error }
            root.warning = { clip: j.clip, node: j.node, text: r.error, edges: false, t: j.t, direction: j.direction }
        }
        var out = { ok: ok, message: root.trackNote, frames: r.frames, clip: j.clip, node: j.node, stopped: r.stopped, lost: r.lost, error: r.error || why }
        root.trackDone(out)
        return out
    }

    // the clicks of this frame with another model
    function again(clip, node, t) { var s = shotAt(clip, node, t); if (s && model) change(clip, node, s.t, mask(clip, node).points, "Object mask with another model") }
    function busy(clip, node, t) { var s = shotAt(clip, node, t); return !!s && ObjectMask.asked.indexOf(shotKey(clip, node, s.t)) >= 0 }
    function url(clip, node, t) {
        var live = tracking && job.clip === clip && job.node === node ? MaskTracker.maskAt(MaskTracker.track, t) : ""
        var name = live || shownAt(clip, node, t), m = mask(clip, node)
        return name ? "image://objectmask/" + encodeURIComponent(name) + "/" + m.grow + "/" + m.soft + "/" + (m.invert ? 1 : 0) + (m.colour ? "-" + m.colour.slice(1) : "") : ""
    }
    Connections {
        target: ObjectMask
        function onResult(r) {
            var k = r.key.split("\n")
            if (k.length !== 3 || (k[0][0] === "/") !== root.ofFiles) return             // asked for by somebody else
            var s = root.mask(k[0], k[1]).shots.find(function(s) { return String(s.t) === k[2] })
            if (!s || r.file && r.file !== s.file) { if (r.id) ObjectMask.drop(r.id); return }
            root.setState(s.file, r.error ? { error: r.error } : { look: r.id || 0, note: r.note, ms: r.ms })
            if (!r.last) return
            root.store.refresher.request()                      // the grade finds the file now
            if (!r.error && root.mask(k[0], k[1]).fine) root.refine(k[0], k[1])
        }
    }
}
