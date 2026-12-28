import QtQuick

// SAMPLE DATA for the Object Mask palette (plan: UI first): no model runs and nothing
// is saved. It answers like the real thing will: clicks, a mask at once, tracking with
// progress, models that are there or not. To be replaced by the real mask task.
Item {
    id: root
    property int revision: 0
    property var masks: new Map()                 // "clip\nnode" -> the mask

    // ---- models: what the user can choose from. A new model = one more entry.
    property var models: [
        { id: "sam21", name: "SAM 2.1", level: "Fast", size: "165 MB", ready: true, small: true,
          need: { small: 1.7, original: 3.2 }, seconds: { small: 0.45, original: 0.8 } },
        { id: "sam3", name: "SAM 3", level: "Accurate", recommended: true, size: "1.9 GB", ready: false, small: false,
          need: { small: 3.5, original: 7.5 }, seconds: { small: 1.0, original: 1.5 } }
    ]
    property string modelId: "sam21"
    property string version: "small"              // "small" (converted, faster) | "original"
    property bool accelerator: false              // NVIDIA only
    readonly property var model: models.find(function(m) { return m.id === modelId })
    readonly property real freeMemory: 6.1        // GB
    property string downloading: ""
    property real downloaded: 0
    property string askConvert: ""                // the model just downloaded: a smaller, faster version too?

    function setModel(id, o) {
        models = models.map(function(m) { return m.id === id ? Object.assign({}, m, o) : m })
    }
    function choose(id) { modelId = id; version = model.small || !model.ready ? "small" : "original" }
    function download(id) { downloading = id; downloaded = 0 }
    function convert(yes) { if (yes) { setModel(askConvert, { small: true }); version = "small" } else version = "original"; askConvert = "" }
    Timer {
        interval: 60; repeat: true; running: root.downloading !== ""
        onTriggered: {
            root.downloaded = Math.min(1, root.downloaded + 0.03)
            if (root.downloaded < 1) return
            var id = root.downloading
            root.downloading = ""; root.setModel(id, { ready: true }); root.askConvert = id
        }
    }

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
