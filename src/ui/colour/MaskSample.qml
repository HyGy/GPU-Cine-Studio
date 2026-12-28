import QtQuick
import VideoEditor 1.0

// SAMPLE DATA for the Object Mask palette (plan: UI first): no model runs and nothing
// is saved. It answers like the real thing will: clicks, a mask at once, tracking with
// progress. To be replaced by the real mask task.
Item {
    id: root
    property int revision: 0
    property var masks: new Map()                 // "clip\nnode" -> the mask

    // ---- the model: chosen here, downloaded and managed in Settings > AI > Models
    readonly property var models: AiModels.models.filter(function(m) { return m.info.task === "object-mask" })
    property string wanted: String(Backend.getSetting("colour/maskModel", ""))
    // the chosen one; without a choice the last one that is here (the list goes from fast to accurate)
    readonly property var model: {
        var here = models.filter(function(m) { return m.state === "ready" })
        return models.find(function(m) { return m.modelId === wanted }) || here[here.length - 1] || models[0] || null
    }
    property bool pretend: false                  // tests: as if the model were here
    readonly property bool modelReady: pretend || !!model && model.state === "ready"
    function choose(id) { wanted = id; Backend.setSetting("colour/maskModel", id) }

    // ---- the mask of a node
    function key(clip, node) { return clip + "\n" + node }
    function mask(clip, node) {
        return masks.get(key(clip, node)) || { points: [], from: 0, to: 0, grow: 0, soft: 10, fine: true, invert: false }
    }
    function put(clip, node, o) { masks.set(key(clip, node), Object.assign({}, mask(clip, node), o)); revision++ }
    function active(clip, node) { return mask(clip, node).points.length > 0 }
    function clear(clip, node) { if (job && job.clip === clip && job.node === node) stop(); masks.delete(key(clip, node)); revision++ }
    // x, y: 0..1 in the clip's picture; t: seconds in the media. frame = one picture's length.
    function addPoint(clip, node, t, x, y, add) {
        var m = mask(clip, node), inside = t >= m.from && t < m.to
        put(clip, node, { points: m.points.concat([{ t: t, x: x, y: y, add: add }]), from: inside ? m.from : t, to: inside ? m.to : t + frame })
    }
    function removePoint(clip, node, i) {
        var p = mask(clip, node).points.slice()
        p.splice(i, 1)
        if (p.length) put(clip, node, { points: p }); else clear(clip, node)
    }
    readonly property real frame: 0.04
    function pointsAt(clip, node, t) {            // [index, point] of this picture
        var out = []
        mask(clip, node).points.forEach(function(p, i) { if (Math.abs(p.t - t) < root.frame * 0.75) out.push({ index: i, point: p }) })
        return out
    }
    function covers(clip, node, t) { var m = mask(clip, node); return m.points.length > 0 && t >= m.from - 0.001 && t < m.to }

    // ---- tracking: only the range grows
    property var job: null                        // { clip, node, a, b: the range before, from, to }
    readonly property bool running: job !== null
    property real progress: 0
    signal done(string message)
    function track(clip, node, direction, from, to) {
        var m = mask(clip, node)
        job = { clip: clip, node: node, a: m.from, b: m.to, from: direction === "forward" ? m.from : from, to: direction === "reverse" ? m.to : to }
        progress = 0
    }
    function stop() { if (job) { job = null; done("Stopped: what was tracked so far stays.") } }
    Timer {
        interval: 80; repeat: true; running: root.running
        onTriggered: {
            root.progress = Math.min(1, root.progress + 0.02)
            var j = root.job, k = root.progress
            root.put(j.clip, j.node, { from: j.a + (j.from - j.a) * k, to: j.b + (j.to - j.b) * k })
            if (root.progress >= 1) { root.job = null; root.done("Tracked. Look at it in the picture; click where it is wrong, then track again from there.") }
        }
    }
}
