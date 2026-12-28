import QtQuick
import VideoEditor 1.0

// The object masks of the Object Mask palette: the clicks of every node, and the masks
// that ObjectMask (src/core/ml/ObjectMask.h) makes of them, one for each picture that was
// clicked, and the track that MaskTracker makes from there through the clip. Not saved yet
// and not used by the grade yet.
Item {
    id: root
    property int revision: 0
    property var masks: new Map()                 // "clip\nnode" -> the mask
    property var timelinePanel: null
    property real frame: 0.04                     // one picture of the timeline, in media time

    // ---- the model: chosen here, downloaded and managed in Settings > AI > Models
    readonly property var models: AiModels.models.filter(function(m) { return m.info.task === "object-mask" && m.state === "ready" })
    property string wanted: String(Backend.getSetting("colour/maskModel", ""))
    // the chosen one; without a choice the last one that fits (the list goes from fast to accurate)
    readonly property var model: models.find(function(m) { return m.modelId === wanted }) || models.filter(function(m) { return !m.half.advised || m.half.uses === "half" }).pop() || models[models.length - 1] || null
    readonly property bool modelReady: model !== null
    // While the palette is open the model stays loaded, so the first click need not wait for it.
    property bool open: false
    readonly property string prepared: open && model ? model.modelId : ""
    onPreparedChanged: ObjectMask.prepare(prepared)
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

    // ---- the mask of a node: { points: [{t, x, y, add, base}], shots: [{t, id, error, note, ms}], track, grow, soft, invert }
    // base: the name of the tracked mask that a click corrects ("" = the clicks find the object).
    // A track is never changed, another one takes its place: so undo only has to name the old one.
    readonly property var none: ({ points: [], shots: [], track: 0, grow: 0, soft: 0, invert: false })
    function key(clip, node) { return clip + "\n" + node }
    function mask(clip, node) { return masks.get(key(clip, node)) || none }
    function put(clip, node, o) { masks.set(key(clip, node), Object.assign({}, mask(clip, node), o)); revision++ }
    function active(clip, node) { var m = mask(clip, node); return m.points.length > 0 || m.track > 0 }
    function near(a, b) { return Math.abs(a - b) < frame * 0.75 }
    function shotAt(clip, node, t) { return mask(clip, node).shots.find(function(s) { return near(s.t, t) }) || null }
    function pointsAt(clip, node, t) {            // [index, point] of this picture
        var out = []
        mask(clip, node).points.forEach(function(p, i) { if (near(p.t, t)) out.push({ index: i, point: p }) })
        return out
    }
    // One change of the clicks = one step of the undo history. all: with the settings too.
    function step(label, clip, node, all, change) {
        function now() { var m = mask(clip, node); return all ? { points: m.points, track: m.track, grow: m.grow, soft: m.soft, invert: m.invert } : { points: m.points, track: m.track } }
        var from = now()
        change()
        if (timelinePanel) timelinePanel.pushMaskStep(label, JSON.stringify({ clip: clip, node: node, from: from, to: now() }))
    }
    Connections {
        target: root.timelinePanel
        function onMaskStepped(step, undo) {
            var s = JSON.parse(step), to = undo ? s.from : s.to, was = root.mask(s.clip, s.node).points
            if (!to.points.length && !to.track) { root.drop(s.clip, s.node); return }
            root.put(s.clip, s.node, to)
            // the pictures whose clicks are others now
            var at = function(l, t) { return JSON.stringify(l.filter(function(p) { return root.near(p.t, t) })) }, seen = []
            was.concat(to.points).forEach(function(p) {
                if (seen.some(function(t) { return root.near(t, p.t) })) return
                seen.push(p.t)
                if (at(was, p.t) !== at(to.points, p.t)) root.find(s.clip, s.node, p.t)
            })
        }
    }
    function clear(clip, node) { if (active(clip, node)) step("Clear object mask", clip, node, true, function() { drop(clip, node) }) }
    function drop(clip, node) {
        mask(clip, node).shots.forEach(function(s) { ObjectMask.cancel(shotKey(clip, node, s.t)); if (s.id) ObjectMask.drop(s.id) })
        masks.delete(key(clip, node)); revision++
    }
    // x, y: 0..1 in the clip's picture; t: seconds in the media. "" = done, else why not
    function addPoint(clip, node, t, x, y, add) {
        var s = shotAt(clip, node, t)
        if (tracking) return "The object is being tracked: stop that first."
        // More clicks are welcome while the model works; only the same place again is not a new one.
        if (busy(clip, node, t) && pointsAt(clip, node, t).some(function(h) { return h.point.add === add && Math.hypot(h.point.x - x, (h.point.y - y) * 0.56) < 0.01 }))
            return "The model is already working on this click."
        var here = pointsAt(clip, node, t), base = here.length ? here[0].point.base || "" : s ? "" : trackedAt(clip, node, t)
        if (!add && !base && !here.some(function(h) { return h.point.add })) return "First click the object itself (+), then what does not belong to it."
        step(add ? "Add mask point" : "Add mask point (take away)", clip, node, false, function() {
            put(clip, node, { points: mask(clip, node).points.concat([{ t: s ? s.t : t, x: x, y: y, add: add, base: base }]) })
            find(clip, node, s ? s.t : t)
        })
        return ""
    }
    function removePoint(clip, node, i) {
        if (tracking) return
        step("Remove mask point", clip, node, false, function() {
            var p = mask(clip, node).points.slice(), t = p.splice(i, 1)[0].t
            put(clip, node, { points: p })
            find(clip, node, t)
        })
    }

    // ---- the model's work
    function shotKey(clip, node, t) { return clip + "\n" + node + "\n" + t }
    function setShot(clip, node, t, o) {          // o null = there is none any more
        var m = mask(clip, node), old = m.shots.find(function(s) { return s.t === t })
        if (old && old.id && (!o || o.id !== undefined && o.id !== old.id)) ObjectMask.drop(old.id)
        var rest = m.shots.filter(function(s) { return s.t !== t })
        if (o) rest.push(Object.assign({ t: t, id: 0 }, old, { error: "", note: "" }, o))
        put(clip, node, { shots: rest })
    }
    function find(clip, node, t) {
        var here = pointsAt(clip, node, t).map(function(h) { return h.point })
        var base = here.length ? here[0].base || "" : ""
        if (!base && !here.some(function(p) { return p.add })) {     // nothing left to find
            ObjectMask.cancel(shotKey(clip, node, t))
            var m = mask(clip, node)
            put(clip, node, { points: m.points.filter(function(p) { return !near(p.t, t) }) })
            setShot(clip, node, t, null)
            if (!active(clip, node)) drop(clip, node)
            return
        }
        var row = timelinePanel ? timelinePanel.findClipRowById(clip) : -1
        if (row < 0 || !model) return
        setShot(clip, node, t, {})
        ObjectMask.find(shotKey(clip, node, t), model.modelId, timelinePanel.clipsModel.get(row).itemPath, t, here, base)
    }
    // the mask that counts at this time, by its name: the clicked one, or that of the track
    function trackedAt(clip, node, t) { var m = mask(clip, node); return m.track ? MaskTracker.maskAt(m.track, t) : "" }
    function nameAt(clip, node, t) { var s = shotAt(clip, node, t); return s && s.id ? String(s.id) : trackedAt(clip, node, t) }

    // ---- following the object through the clip
    property var job: null                        // {clip, node} while it runs
    readonly property bool tracking: job !== null
    property string trackNote: ""                 // how the last one ended
    signal trackDone(var r)                       // {ok, message, frames}
    // media: WindowTrackTask.media(); direction forward | reverse | both. "" = started, else why not
    function track(clip, node, media, t, direction) {
        if (tracking) return "An object is being tracked already."
        if (media.why) return media.why
        if (!model) return "Download a model first (Models...)."
        if (ObjectMask.asked.length) return "The mask is still being made: wait for it first."
        var name = nameAt(clip, node, t), s = shotAt(clip, node, t)
        if (!name) return active(clip, node) ? "No mask on this frame: go to a frame that has one, or click the object here too." : "Click the object first."
        var why = MaskTracker.start({ model: model.modelId, path: media.path, from: media.from, to: media.to, at: s ? s.t : t, mask: name, direction: direction,
                                      base: mask(clip, node).track,
                                      marks: mask(clip, node).shots.filter(function(o) { return o.id && o !== s }).map(function(o) { return { t: o.t, mask: String(o.id) } }) })
        if (why) return why
        trackNote = ""
        job = { clip: clip, node: node, start: media.start, from: media.from, speed: media.speed }
        return ""
    }
    Connections {
        target: MaskTracker
        function onFinished(r) {
            var j = root.job
            root.job = null
            if (!j) return
            var ok = r.track > 0 && root.active(j.clip, j.node)
            if (ok) root.step("Track object mask", j.clip, j.node, false, function() { root.put(j.clip, j.node, { track: r.track }) })
            else if (r.track > 0) MaskTracker.drop(r.track)
            var lost = r.lost.map(function(t) { return (j.start + (t - j.from) / j.speed).toFixed(2) }).join(" and ")
            root.trackNote = r.error ? r.error : lost ? "The object is not seen any more from " + lost + " s. If it is there again later, click it there and track on."
                : r.stopped ? "Stopped." : !ok ? "There is no more frame of the clip in this direction." : r.note ? "It " + r.note : ""
            root.trackDone({ ok: ok, message: root.trackNote, frames: r.frames })
        }
    }

    function again(clip, node, t) { var s = shotAt(clip, node, t); if (s) find(clip, node, s.t) }     // with another model
    function busy(clip, node, t) { var s = shotAt(clip, node, t); return !!s && ObjectMask.asked.indexOf(shotKey(clip, node, s.t)) >= 0 }
    function url(clip, node, t) {
        var name = nameAt(clip, node, t), m = mask(clip, node)
        return name ? "image://objectmask/" + name + "/" + m.grow + "/" + m.soft + "/" + (m.invert ? 1 : 0) : ""
    }
    Connections {
        target: ObjectMask
        function onResult(r) {
            var k = r.key.split("\n"), t = Number(k[2])
            if (k.length !== 3) return             // asked for by somebody else
            if (!root.mask(k[0], k[1]).shots.some(function(s) { return s.t === t })) { if (r.id) ObjectMask.drop(r.id); return }
            root.setShot(k[0], k[1], t, r.error ? { error: r.error } : { id: r.id, note: r.note, ms: r.ms })
        }
    }
}
