.pragma library
// Key (matte) side of the node graph: the blue key ports of the corrector
// nodes, Key Mixer nodes and the blue key links between them. The data is the
// grade's keyMixers / keyLinks, handed in by ColourStaticStore.keyGraph() as
// {mixers: [{id, x, y, inputs, modes: [{mode, invert}]}], links: [{from, to, port}]}.
// Geometry in the node editor's world coordinates, next to GradeGraph.layout().

var KMIX_W = 44

function linkKey(l) { return l.from + "~" + l.to + "#" + (l.port || 0) }

// lay: GradeGraph.layout() result; kg: the clip's key graph; drag: {id, dx, dy} of a key mixer.
// alpha: the output has a key input too ("out"): how opaque the finished picture is
function layout(lay, kg, drag, alpha) {
    var res = { ports: {}, mixers: {}, mixerIds: [], links: [] }
    kg = kg || { mixers: [], links: [] }
    for (var id in lay.nodes) {
        var b = lay.nodes[id]
        if (b.mixer || b.type !== "corrector") continue
        var y = b.top + b.h - 13
        res.ports[id] = { kin: [{ x: b.left, y: y, port: 0, used: false }], kout: { x: b.left + b.w, y: y } }
    }
    kg.mixers.forEach(function(m) {
        var ins = 0
        kg.links.forEach(function(l) { if (l.to === m.id) ins = Math.max(ins, (l.port || 0) + 1) })
        var nin = Math.max(2, ins + 1, m.inputs || 0)
        var cx = m.x + (drag && drag.id === m.id ? drag.dx : 0), cy = m.y + (drag && drag.id === m.id ? drag.dy : 0)
        var h = Math.max(44, nin * 16 + 12), left = cx - KMIX_W / 2, top = cy - h / 2
        var kin = []
        for (var p = 0; p < nin; p++) {
            var im = (m.modes || [])[p] || {}
            kin.push({ x: left, y: cy + (p - (nin - 1) / 2) * 16, port: p, used: false, mode: im.mode || "add", invert: im.invert === true })
        }
        res.mixers[m.id] = { id: m.id, x: cx, y: cy, w: KMIX_W, h: h, left: left, top: top, nin: nin }
        res.mixerIds.push(m.id)
        res.ports[m.id] = { kin: kin, kout: { x: left + KMIX_W, y: cy } }
    })
    if (alpha) {
        var o = lay.out
        res.alpha = { x: o.x, y: o.y + o.h / 2 + 30, w: o.w, h: 22 }
        res.ports["out"] = { kin: [{ x: o.x - o.w / 2, y: res.alpha.y, port: 0, used: false }], kout: null }
    }
    kg.links.forEach(function(l) {
        var a = res.ports[l.from], t = res.ports[l.to]
        if (!a || !t || !t.kin[l.port || 0]) return
        var pin = t.kin[l.port || 0]
        pin.used = true
        res.links.push({ from: l.from, to: l.to, port: l.port || 0, key: linkKey(l), x1: a.kout.x, y1: a.kout.y, x2: pin.x, y2: pin.y })
    })
    return res
}

function distToSegment(px, py, x1, y1, x2, y2) {
    var dx = x2 - x1, dy = y2 - y1, L = dx * dx + dy * dy
    var t = L > 0 ? Math.max(0, Math.min(1, ((px - x1) * dx + (py - y1) * dy) / L)) : 0
    return Math.hypot(px - (x1 + t * dx), py - (y1 + t * dy))
}

// {kind: "kout" | "kin" | "kmixer" | "klink" | "", id, port, key}
function hit(kl, wx, wy, r) {
    var inp = inputAt(kl, wx, wy, r / 1.4)
    for (var id in kl.ports) {
        var p = kl.ports[id]
        if (p.kout && Math.hypot(wx - p.kout.x, wy - p.kout.y) <= r) return { kind: "kout", id: id }
        if (inp && inp.id === id) return { kind: "kin", id: id, port: inp.port }
    }
    for (var j = kl.mixerIds.length - 1; j >= 0; j--) {
        var m = kl.mixers[kl.mixerIds[j]]
        if (wx >= m.left && wx <= m.left + m.w && wy >= m.top && wy <= m.top + m.h) return { kind: "kmixer", id: m.id }
    }
    for (var k = 0; k < kl.links.length; k++) {
        var l = kl.links[k]
        if (distToSegment(wx, wy, l.x1, l.y1, l.x2, l.y2) <= r * 0.6) return { kind: "klink", key: l.key }
    }
    return { kind: "" }
}

// key input nearest to (wx, wy), or null: zoomed out, the inputs of a Key Mixer
// are closer to each other than the reach of the mouse
function inputAt(kl, wx, wy, r) {
    var best = null, dist = r * 1.4
    for (var id in kl.ports) {
        var p = kl.ports[id]
        for (var i = 0; i < p.kin.length; i++) {
            var d = Math.hypot(wx - p.kin[i].x, wy - p.kin[i].y)
            if (d <= dist) { dist = d; best = { id: id, port: i } }
        }
    }
    return best
}
