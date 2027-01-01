.pragma library

// Pure helpers of the Colour tab's node graph (no QML): the grade entry
// {id,type:"grade",enabled,nodes:[{id,type,enabled,label,x,y,params}],
//  links:[{from,to,port[,fromPort]}]} with the pseudo nodes "src" / "out".
// fromPort: which output of a splitter (0 red, 1 green, 2 blue). Where one string
// stands for an output it is the node's id, for a splitter "<id>@<fromPort>".
// Every edit function takes a grade object (a private copy), changes it and
// returns true, or returns false / a reason string and leaves it unusable
// (the caller drops it). valid() re-checks the engine's rules
// (EditCommands.cpp checkGradeEntry) so the UI never writes a graph the
// engine rejects.

var NODE_W = 104, NODE_H = 82, THUMB_H = 54, MIX_W = 44, TAB_W = 30, TAB_H = 28
var COL = 150, ROW = 112

function isMixer(n) { return !!n && (n.type === "parallel" || n.type === "layer") }

function isCombiner(n) { return !!n && n.type === "combiner" }
function isSplitter(n) { return !!n && n.type === "splitter" }
function isMedia(n) { return !!n && n.type === "media" }                       // a picture from a file: no input
// "Track Between": the picture goes on as it is; what the node selects is cut out of the finished
// picture and lies above the tracks over the clip, up to params.over. One per grade, the last node.
function isBetween(n) { return !!n && n.type === "between" }
function betweenOf(g) { return (g && g.nodes.filter(isBetween)[0]) || null }
// can it have a selection (qualifier, windows, object mask)?
function selects(n) { return !!n && (n.type === "corrector" || n.type === "between") }
// [param, label, from, to, default] of its sliders
var MEDIA_PARAMS = [["scale", "Scale", 1, 400, 100], ["x", "Position X", -100, 100, 0], ["y", "Position Y", -100, 100, 0], ["opacity", "Opacity", 0, 100, 100]]
function isSmall(n) { return isMixer(n) || isCombiner(n) || isSplitter(n) }     // the narrow boxes with an icon
function ports(n) { return isMixer(n) || isCombiner(n) }                       // more than one input

function outRef(l) { return l.fromPort ? l.from + "@" + l.fromPort : l.from }
function outId(ref) { return String(ref).split("@")[0] }
function outPort(ref) { return parseInt(String(ref).split("@")[1]) || 0 }
function makeLink(ref, to, port) {
    var l = { from: outId(ref), to: to, port: port }
    if (outPort(ref)) l.fromPort = outPort(ref)
    return l
}
function setFrom(l, ref) { l.from = outId(ref); if (outPort(ref)) l.fromPort = outPort(ref); else delete l.fromPort }
// the output's place in the layout, or null
function outPoint(lay, ref) {
    if (ref === "src") return lay.src.out
    var b = lay.nodes[outId(ref)]
    return b ? b.outs[outPort(ref)] || null : null
}

function nodeById(g, id) {
    if (!g) return null
    for (var i = 0; i < g.nodes.length; i++) if (g.nodes[i].id === id) return g.nodes[i]
    return null
}

// The grade's links: the stored ones, or the serial chain of the node order.
function links(g) {
    if (!g) return []
    if (g.links) return g.links
    var out = [], prev = "src"
    for (var i = 0; i < g.nodes.length; i++) {
        out.push({ from: prev, to: g.nodes[i].id, port: 0 })
        prev = g.nodes[i].id
    }
    if (g.nodes.length) out.push({ from: prev, to: "out", port: 0 })
    return out
}

function linkKey(l) { return l.from + ">" + l.to + "#" + (l.port || 0) }

// Longest distance from src (src = 0); nodes without inputs sit at 1.
function depths(g) {
    var ls = links(g), d = { src: 0 }, busy = {}
    var inputs = {}
    ls.forEach(function(l) { (inputs[l.to] = inputs[l.to] || []).push(l.from) })
    function dep(id) {
        if (d[id] !== undefined) return d[id]
        if (busy[id]) return 1
        busy[id] = true
        var m = 0, ins = inputs[id] || []
        for (var i = 0; i < ins.length; i++) m = Math.max(m, dep(ins[i]))
        busy[id] = false
        d[id] = m + 1
        return d[id]
    }
    g.nodes.forEach(function(n) { dep(n.id) })
    return d
}

function inCount(g, id) {
    var c = 0
    links(g).forEach(function(l) { if (l.to === id) c++ })
    return c
}

// Everything the canvas needs: boxes, ports, links, which nodes are on the
// src -> out path. `drag` {id,dx,dy} moves one node visually.
// `view` {l, r, cy, margin} (world units, optional): the visible area - Source / Output are then pinned to
// its left / right edge and vertical centre (moving outward only when the nodes reach past them).
function layout(g, drag, view) {
    var res = { nodes: {}, links: [], onPath: {}, src: null, out: null, bounds: null, order: [] }
    if (!g) g = { nodes: [] }
    var ls = links(g)
    var dp = depths(g)
    var rows = {}
    var cnt = {}
    g.nodes.forEach(function(n) {
        var ins = 0
        ls.forEach(function(l) { if (l.to === n.id) ins++ })
        var mixer = isSmall(n), three = isCombiner(n) || isSplitter(n)
        var nin = isCombiner(n) ? 3 : isMixer(n) ? Math.max(ins + 1, n.inputs || 0) : isMedia(n) ? 0 : 1      // + the empty extra input (n.inputs: "Add One Input")
        var w = mixer ? MIX_W : NODE_W
        var h = three ? 70 : mixer ? Math.max(44, nin * 16 + 12) : NODE_H
        var taken = {}
        ls.forEach(function(l) { if (l.to === n.id) taken[l.port || 0] = true })
        var cx, cy
        if (typeof n.x === "number" && typeof n.y === "number") { cx = n.x; cy = n.y }
        else {
            var d = dp[n.id] || 1
            var r = cnt[d] = (cnt[d] === undefined ? 0 : cnt[d] + 1)
            cx = d * COL; cy = r * ROW
        }
        if (drag && drag.id === n.id) { cx += drag.dx; cy += drag.dy }
        var top = cy - h / 2, left = cx - w / 2
        var ports = []
        for (var p = 0; p < nin; p++) {
            ports.push({ x: left, y: mixer ? cy + (p - (nin - 1) / 2) * (three ? 20 : 16) : top + 4 + THUMB_H / 2, port: p, used: !!taken[p] })
        }
        var outs = isSplitter(n) ? [-20, 0, 20].map(function(d) { return { x: left + w, y: cy + d } })
                                 : [{ x: left + w, y: mixer ? cy : top + 4 + THUMB_H / 2 }]
        res.nodes[n.id] = { id: n.id, x: cx, y: cy, w: w, h: h, left: left, top: top, mixer: mixer, type: n.type,
                            ins: ports, outs: outs, out: outs[0] }
        res.order.push(n.id)
    })
    // src / out tabs: fixed fences left and right of the graph. They depend on the graph's structure
    // (depths) and on where the nodes are STORED (a drag in progress is ignored), never on the dragged
    // node - so moving a single node moves only that node, not Source/Output with it.
    var maxDepth = 1, minL0 = 1e9, maxR0 = -1e9
    g.nodes.forEach(function(n) {
        maxDepth = Math.max(maxDepth, dp[n.id] || 1)
        var b = res.nodes[n.id]
        var dx = drag && drag.id === n.id ? drag.dx : 0
        minL0 = Math.min(minL0, b.left - dx); maxR0 = Math.max(maxR0, b.left - dx + b.w)
    })
    var left = Math.min(COL - NODE_W / 2, minL0), right = Math.max(maxDepth * COL + NODE_W / 2, maxR0)
    var ty = -(NODE_H / 2) + 4 + THUMB_H / 2         // the input port height of the first row
    var sx = left - 80 - TAB_W / 2, ox = right + 80 + TAB_W / 2
    if (view) {          // pinned to the visible area's left / right edge, vertically centred ...
        var gap = 50
        sx = view.l + view.margin + TAB_W / 2
        ox = view.r - view.margin - TAB_W / 2
        // ... and only pushed outward when the nodes reach past them
        if (minL0 < 1e8) { sx = Math.min(sx, minL0 - gap - TAB_W / 2); ox = Math.max(ox, maxR0 + gap + TAB_W / 2) }
        ty = view.cy
    }
    res.src = { x: sx, y: ty, w: TAB_W, h: TAB_H }
    res.out = { x: ox, y: ty, w: TAB_W, h: TAB_H }
    var on = 0
    ls.forEach(function(l) { if (l.to === "out" && res.nodes[l.from]) on++; if (l.to === "out" && l.from === "src") on++ })
    res.src.out = { x: res.src.x + TAB_W / 2, y: res.src.y }
    res.out.ins = [{ x: res.out.x - TAB_W / 2, y: res.out.y, port: 0, used: on > 0 }]
    res.out.id = "out"; res.src.id = "src"
    // links
    ls.forEach(function(l) {
        var a = outPoint(res, outRef(l))
        var tgt = l.to === "out" ? res.out : res.nodes[l.to]
        if (!a || !tgt) return
        var pin = tgt.ins[l.port || 0]
        if (!pin) return
        res.links.push({ from: l.from, ref: outRef(l), to: l.to, port: l.port || 0, key: linkKey(l), x1: a.x, y1: a.y, x2: pin.x, y2: pin.y })
    })
    // on the src -> out path: reachable from src and reaching out
    var fwd = {}, bwd = {}
    var changed = true
    fwd["src"] = true
    g.nodes.forEach(function(n) { if (isMedia(n)) fwd[n.id] = true })
    while (changed) { changed = false; ls.forEach(function(l) { if (fwd[l.from] && !fwd[l.to]) { fwd[l.to] = true; changed = true } }) }
    bwd["out"] = true
    changed = true
    while (changed) { changed = false; ls.forEach(function(l) { if (bwd[l.to] && !bwd[l.from]) { bwd[l.from] = true; changed = true } }) }
    g.nodes.forEach(function(n) { if (fwd[n.id] && bwd[n.id]) res.onPath[n.id] = true })
    res.links.forEach(function(l) { l.onPath = !!fwd[l.from] && !!bwd[l.to] })
    // bounds (with the label row above the boxes)
    var x0 = res.src.x - TAB_W / 2, x1 = res.out.x + TAB_W / 2, y0 = Math.min(res.src.y, res.out.y) - TAB_H / 2, y1 = Math.max(res.src.y, res.out.y) + TAB_H / 2
    for (var q in res.nodes) {
        var b = res.nodes[q]
        x0 = Math.min(x0, b.left); x1 = Math.max(x1, b.left + b.w); y0 = Math.min(y0, b.top - 18); y1 = Math.max(y1, b.top + b.h)
    }
    res.bounds = { x: x0, y: y0, w: x1 - x0, h: y1 - y0 }
    return res
}

function distToSegment(px, py, x1, y1, x2, y2) {
    var dx = x2 - x1, dy = y2 - y1, l2 = dx * dx + dy * dy
    var t = l2 > 0 ? Math.max(0, Math.min(1, ((px - x1) * dx + (py - y1) * dy) / l2)) : 0
    var qx = x1 + t * dx, qy = y1 + t * dy
    return Math.hypot(px - qx, py - qy)
}

// What is under the world point? r = port radius in world units.
// {kind: "out"|"inport"|"node"|"link"|"none", id, port, key}; "out" has ref, the output itself
// "inport": an input port WITH a link (its end can be grabbed); empty input
// ports are drop targets only (see inputAt()).
function hit(lay, wx, wy, r, selectedId) {
    var id, o
    if (Math.hypot(wx - lay.src.out.x, wy - lay.src.out.y) <= r) return { kind: "out", id: "src", ref: "src" }
    // the nearest one: zoomed out, a splitter's outputs (a combiner's inputs) are closer than r
    var near = null, nd = r, d
    for (var i = lay.order.length - 1; i >= 0; i--) {
        id = lay.order[i]
        for (var u = 0; u < lay.nodes[id].outs.length; u++) {
            o = lay.nodes[id].outs[u]
            d = Math.hypot(wx - o.x, wy - o.y)
            if (d <= nd) { nd = d; near = { kind: "out", id: id, ref: u ? id + "@" + u : id } }
        }
    }
    if (near) return near
    for (var j = 0; j < lay.links.length; j++) {
        var l = lay.links[j]
        d = Math.hypot(wx - l.x2, wy - l.y2)
        if (d <= nd) { nd = d; near = { kind: "inport", id: l.to, port: l.port, key: l.key } }
    }
    if (near) return near
    // an input without a link: a link can be dragged from it backwards
    var free = null
    lay.order.concat("out").forEach(function(nid) {
        (nid === "out" ? lay.out : lay.nodes[nid]).ins.forEach(function(p) {
            var dp = Math.hypot(wx - p.x, wy - p.y)
            if (!p.used && dp <= nd) { nd = dp; free = { kind: "emptyin", id: nid, port: p.port } }
        })
    })
    if (free) return free
    var ids = lay.order.slice().reverse()
    if (selectedId && lay.nodes[selectedId]) ids.unshift(selectedId)
    for (var k = 0; k < ids.length; k++) {
        var b = lay.nodes[ids[k]]
        if (wx >= b.left && wx <= b.left + b.w && wy >= b.top && wy <= b.top + b.h) return { kind: "node", id: b.id }
    }
    // the whole Source / Output tab acts as its port
    if (inTab(lay.src, wx, wy)) return { kind: "out", id: "src", ref: "src" }
    // (dropping a link dragged from Output on a node's output replaces the link Output has)
    if (inTab(lay.out, wx, wy)) return { kind: "emptyin", id: "out", port: 0 }
    for (var m = 0; m < lay.links.length; m++) {
        var ln = lay.links[m]
        if (distToSegment(wx, wy, ln.x1, ln.y1, ln.x2, ln.y2) <= r * 0.7) return { kind: "link", key: ln.key }
    }
    return { kind: "none" }
}

function inTab(t, wx, wy) { return Math.abs(wx - t.x) <= t.w / 2 && Math.abs(wy - t.y) <= t.h / 2 }

// The output near the world point (its string, see the top), or "". Boxes count too.
function outputAt(lay, wx, wy, r) {
    var best = "", bd = r * 1.6
    lay.order.concat("src").forEach(function(id) {
        (id === "src" ? [lay.src.out] : lay.nodes[id].outs).forEach(function(o, u) {
            var d = Math.hypot(wx - o.x, wy - o.y)
            if (d <= bd) { bd = d; best = u ? id + "@" + u : id }
        })
    })
    if (best !== "") return best
    for (var i = lay.order.length - 1; i >= 0; i--) {
        var b = lay.nodes[lay.order[i]]
        if (wx >= b.left && wx <= b.left + b.w && wy >= b.top && wy <= b.top + b.h) return b.id
    }
    return inTab(lay.src, wx, wy) ? "src" : ""
}

// The input port near the world point: {id, port} or null. A node's own
// box counts too (drop anywhere on a one-input node = its input).
function inputAt(lay, wx, wy, r) {
    var best = null, bd = 1e9
    function test(id, p) {
        var d = Math.hypot(wx - p.x, wy - p.y)
        if (d <= r * 1.6 && d < bd) { bd = d; best = { id: id, port: p.port } }
    }
    lay.order.forEach(function(id) { lay.nodes[id].ins.forEach(function(p) { test(id, p) }) })
    test("out", lay.out.ins[0])
    if (best) return best
    for (var i = lay.order.length - 1; i >= 0; i--) {
        var b = lay.nodes[lay.order[i]]
        if (wx >= b.left && wx <= b.left + b.w && wy >= b.top && wy <= b.top + b.h) {
            if (b.type === "combiner") {                                   // the first empty input
                var e = b.ins.filter(function(p) { return !p.used })[0]
                return e ? { id: b.id, port: e.port } : null
            }
            if (b.type !== "splitter" && b.mixer) return { id: b.id, port: b.ins.length - 1 }       // the empty extra input
            return b.ins.length ? { id: b.id, port: 0 } : null
        }
    }
    if (inTab(lay.out, wx, wy)) return { id: "out", port: 0 }
    return null
}

// ----- structure ------------------------------------------------------

// Is `target` reachable from `start` along the picture and key links (start included)?
function reaches(g, start, target) {
    if (start === target) return true
    var ls = links(g).concat(g.keyLinks || []), seen = {}, stack = [start]
    while (stack.length) {
        var c = stack.pop()
        if (c === target) return true
        if (seen[c]) continue
        seen[c] = true
        ls.forEach(function(l) { if (l.from === c) stack.push(l.to) })
    }
    return false
}

function descendants(g, id) {
    var ls = links(g), seen = {}, stack = [id], out = []
    while (stack.length) {
        var c = stack.pop()
        ls.forEach(function(l) {
            if (l.from === c && !seen[l.to] && l.to !== "out") { seen[l.to] = true; out.push(l.to); stack.push(l.to) }
        })
    }
    return out
}

function wouldCycle(g, from, to) {
    from = outId(from)
    if (from === "src" || to === "out") return false
    return reaches(g, to, from)         // from is downstream of to (or the same node)
}

// Explicit links and positions for every node (first edit of an old grade).
function materialize(g) {
    var lay = layout(g, null)
    if (!g.links) g.links = links(g).map(function(l) { return makeLink(outRef(l), l.to, l.port || 0) })
    g.nodes.forEach(function(n) {
        if (typeof n.x !== "number" || typeof n.y !== "number") {
            var b = lay.nodes[n.id]
            n.x = Math.round(b.x); n.y = Math.round(b.y)
        }
    })
}

// Mixer ports 0..k-1 without gaps, order kept.
function compact(g, id) {
    var mine = g.links.filter(function(l) { return l.to === id })
    mine.sort(function(a, b) { return (a.port || 0) - (b.port || 0) })
    mine.forEach(function(l, i) { l.port = i })
}

function removeLinksOf(g, pred) {
    var gone = []
    g.links = g.links.filter(function(l) { if (pred(l)) { gone.push(l); return false } return true })
    return gone
}

function connect(g, from, to, port) {
    if (from === "out") return "nothing comes out of Output"
    if (to === "src") return "nothing goes into Source"
    if (from === "src" && to === "out") {
        if (!betweenOf(g)) return "Source cannot be linked straight to Output"
        to = betweenOf(g).id
    }
    if (from !== "src" && !nodeById(g, outId(from))) return "unknown node " + from
    var tn = to === "out" ? null : nodeById(g, to)
    if (to !== "out" && !tn) return "unknown node " + to
    if (isMedia(tn)) return "a Media node has no input"
    if (wouldCycle(g, from, to)) return "cycle"
    var mixer = isMixer(tn)
    if (isCombiner(tn)) port = Math.max(0, Math.min(port || 0, 2))
    else if (!mixer) port = 0
    var used = g.links.filter(function(l) { return l.to === to }).length
    if (mixer) port = Math.max(0, Math.min(port || 0, used))
    var cur = null
    g.links.forEach(function(l) { if (l.to === to && (l.port || 0) === port) cur = l })
    if (cur && outRef(cur) === from) return "same"
    if (cur) removeLinksOf(g, function(l) { return l === cur })
    // inserting into a mixer's middle: shift the ports at/after it up
    if (mixer && !cur) g.links.forEach(function(l) { if (l.to === to && (l.port || 0) >= port) l.port = (l.port || 0) + 1 })
    g.links.push(makeLink(from, to, port))
    if (mixer) compact(g, to)
    return true
}

// Track Between stays the last node: what an edit put after it, or linked to Output beside
// it, comes before it.
function keepLast(g) {
    var B = betweenOf(g)
    if (!B || !g.links && g.nodes[g.nodes.length - 1] === B) return
    materialize(g)
    function source(id) { var l = g.links.filter(function(x) { return x.to === id })[0]; return l ? outRef(l) : "" }
    var into = source(B.id), last = source("out")
    if (last === "" || last === B.id) last = into
    var after = g.links.filter(function(l) { return l.from === B.id && l.to !== "out" })
    removeLinksOf(g, function(l) { return l.from === B.id || l.to === B.id || l.to === "out" })
    if (into !== "") after.forEach(function(l) { g.links.push(makeLink(into, l.to, l.port || 0)) })
    else after.forEach(function(l) { if (isMixer(nodeById(g, l.to))) compact(g, l.to) })
    if (last !== "") g.links.push(makeLink(last, B.id, 0))
    g.links.push(makeLink(B.id, "out", 0))
    var b = last === "" ? null : layout(g, null).nodes[outId(last)]
    if (b) B.x = Math.max(B.x, Math.round(b.x + b.w / 2 + 46 + NODE_W / 2))
}

function addBetween(g) {
    if (betweenOf(g)) return null
    materialize(g)
    var B = makeNode(g, "between"), last = lastBeforeOut(g), b = layout(g, null).nodes[last]
    if (last === "" && !g.nodes.length) last = "src"
    B.x = b ? Math.round(b.x + b.w / 2 + 46 + NODE_W / 2) : COL
    B.y = b ? Math.round(b.y) : 0
    g.nodes.push(B)
    if (last === "src") g.links.push(makeLink("src", B.id, 0))
    keepLast(g)
    return B
}

function removeLink(g, key) {
    var B = betweenOf(g)
    if (B && key === linkKey({ from: B.id, to: "out", port: 0 })) return "Track Between is always the last node before Output"
    var gone = removeLinksOf(g, function(l) { return linkKey(l) === key })
    if (!gone.length) return false
    gone.forEach(function(l) { var n = nodeById(g, l.to); if (isMixer(n)) compact(g, l.to) })
    return true
}

function removeNode(g, id) {
    var i = -1
    g.nodes.forEach(function(n, k) { if (n.id === id) i = k })
    if (i < 0) return false
    var n = g.nodes[i]
    if (n.locked) return "the node is locked"
    var ins = g.links.filter(function(l) { return l.to === id })
    var outs = g.links.filter(function(l) { return l.from === id })
    var bridge = !isSmall(n) && ins.length === 1 && outs.length === 1
    if (bridge && ins[0].from === "src" && outs[0].to === "out") bridge = false     // Source -> Output is not allowed
    var src = bridge ? outRef(ins[0]) : null, tgt = bridge ? outs[0].to : null, tport = bridge ? (outs[0].port || 0) : 0
    removeLinksOf(g, function(l) { return l.from === id || l.to === id })
    if (g.keyLinks) {
        g.keyLinks = g.keyLinks.filter(function(l) { return l.from !== id && l.to !== id })
        if (!g.keyLinks.length) delete g.keyLinks
    }
    g.nodes.splice(i, 1)
    if (bridge) {
        var tnode = tgt === "out" ? null : nodeById(g, tgt)
        if (isMixer(tnode)) g.links.forEach(function(l) { if (l.to === tgt && (l.port || 0) >= tport) l.port = (l.port || 0) + 1 })
        g.links.push(makeLink(src, tgt, tport))
    }
    outs.forEach(function(l) { var t = l.to === "out" ? null : nodeById(g, l.to); if (isMixer(t)) compact(g, l.to) })
    return true
}

function newId(g) {
    var max = 0
    g.nodes.forEach(function(n) { var m = /^n(\d+)$/.exec(n.id); if (m) max = Math.max(max, parseInt(m[1])) })
    return "n" + (max + 1)
}

function makeNode(g, type) {
    var n = { id: newId(g), type: type, enabled: true, label: "", params: {} }
    if (type === "lut3d") n.params = { "lut-file": "", intensity: 1.0 }
    if (type === "layer") n.params = { mode: "normal", opacity: 1.0 }
    if (type === "media") n.params = { location: "" }
    return n
}

// Right-click "Add Node" on empty canvas: a node at (x, y), linked to nothing.
function addFree(g, type, x, y) {
    materialize(g)
    var n = makeNode(g, type)
    n.x = Math.round(x); n.y = Math.round(y)
    g.nodes.push(n)
    return n
}

// "Cleanup Node Graph": x/y of every node from its depth (columns) and its
// order within the depth (rows), like the default layout.
function cleanup(g) {
    materialize(g)
    var dp = depths(g), rows = {}
    g.nodes.forEach(function(n) {
        var d = dp[n.id] || 1
        var r = rows[d] = (rows[d] === undefined ? 0 : rows[d] + 1)
        n.x = d * COL; n.y = r * ROW
    })
    var most = 0                                    // the Key Mixers: a row of their own below
    for (var k in rows) most = Math.max(most, rows[k])
    ;(g.keyMixers || []).forEach(function(m, i) { m.x = (i + 1.5) * COL; m.y = (most + 1) * ROW })
    return true
}

// Mixer "Add One Input" / "Remove One Input": the number of visible input
// ports (n.inputs, layout only; the engine takes any number of ports).
function inputCount(g, id) {
    var n = nodeById(g, id)
    return n && isMixer(n) ? Math.max(inCount(g, id) + 1, n.inputs || 0) : 1
}
function canRemoveInput(g, id) {
    var n = nodeById(g, id)
    return !!n && isMixer(n) && inputCount(g, id) > 2 && inputCount(g, id) > inCount(g, id) + 1
}
function addInput(g, id) {
    var n = nodeById(g, id)
    if (!n || !isMixer(n)) return false
    n.inputs = inputCount(g, id) + 1
    return true
}
function removeInput(g, id) {
    if (!canRemoveInput(g, id)) return false
    nodeById(g, id).inputs = inputCount(g, id) - 1
    return true
}

function shift(g, ids, dx) {
    ids.forEach(function(id) { var n = nodeById(g, id); if (n) n.x += dx })
}

// the node (id) that feeds Output (or the Track Between there), "src" when src does, "" when none
function lastBeforeOut(g) {
    var r = ""
    var B = betweenOf(g), end = B ? B.id : "out"
    g.links.forEach(function(l) { if (l.to === end) r = l.from })
    return r
}

// A serial node between `id` and what feeds it (port 0), in its place; `id` and
// what follows move on. Returns the new node, null when nothing feeds `id`.
function addBefore(g, id, type) {
    materialize(g)
    var t = nodeById(g, id), l = g.links.filter(function(x) { return x.to === id && !(x.port > 0) })[0]
    if (!t || !l) return null
    var n = makeNode(g, type)
    n.x = t.x; n.y = t.y
    shift(g, [id].concat(descendants(g, id)), COL)
    l.to = n.id
    g.nodes.splice(g.nodes.indexOf(t), 0, n)
    g.links.push({ from: n.id, to: id, port: 0 })
    return n
}

// A serial node after `sel` ("" = the one before Output). Returns the new node or null.
function addSerial(g, sel, type) {
    materialize(g)
    if (!sel || (sel !== "src" && !nodeById(g, sel)) || isBetween(nodeById(g, sel))) sel = lastBeforeOut(g)
    var others = g.nodes.filter(function(n) { return !isBetween(n) })
    if (!sel) sel = others.length ? others[others.length - 1].id : "src"
    var s = sel === "src" ? null : nodeById(g, sel)
    if (isSplitter(s)) return null                  // which of its three outputs?
    var n = makeNode(g, type)
    var lay = layout(g, null)
    var sb = s ? lay.nodes[sel] : null
    var outs = g.links.filter(function(l) { return l.from === sel })
    var dx = isMixer(n) ? 90 : COL
    n.x = sb ? Math.round(sb.x + (sb.w / 2) + NODE_W / 2 + 46) : Math.round(lay.src.x + TAB_W / 2 + 46 + NODE_W / 2)
    n.y = sb ? Math.round(sb.y) : Math.round(lay.src.y)
    if (sb && !sb.mixer) n.y = Math.round(sb.y)
    shift(g, descendants(g, sel), COL)
    outs.forEach(function(l) { l.from = n.id })
    g.nodes.push(n)
    g.links.push({ from: sel, to: n.id, port: 0 })
    if (!outs.length && !g.links.some(function(l) { return l.to === "out" && !isBetween(nodeById(g, l.from)) }) && !s) {
        removeLinksOf(g, function(l) { return l.to === "out" })
        g.links.push({ from: n.id, to: "out", port: 0 })
    }
    return n
}

// Alt+Y: Splitter, a corrector for each channel, Combiner, after `sel` like a serial
// node. Returns the red channel's corrector or null.
function addSplitter(g, sel) {
    var S = addSerial(g, sel, "splitter")
    if (!S) return null
    var after = g.links.filter(function(l) { return l.from === S.id })
    shift(g, descendants(g, S.id), COL + 60)
    S.x -= (NODE_W - MIX_W) / 2
    var C = makeNode(g, "combiner"), first = null
    g.nodes.push(C)
    after.forEach(function(l) { l.from = C.id })
    ;["Red", "Green", "Blue"].forEach(function(name, i) {
        var n = makeNode(g, "corrector")
        n.label = name; n.x = S.x + MIX_W / 2 + 46 + NODE_W / 2; n.y = S.y + (i - 1) * ROW
        g.nodes.push(n)
        g.links.push(makeLink(i ? S.id + "@" + i : S.id, n.id, 0), makeLink(n.id, C.id, i))
        if (!i) first = n
    })
    C.x = first.x + NODE_W / 2 + 46 + MIX_W / 2; C.y = S.y
    return first
}

// Alt+P / Alt+L: a new corrector branch beside `sel`, merged by a mixer of
// `mixType` (an existing one after sel is extended, else one is created).
// Returns {node, mixer} or null.
function addBranch(g, sel, mixType) {
    materialize(g)
    if (!sel || !nodeById(g, sel) || isBetween(nodeById(g, sel))) {
        var last = lastBeforeOut(g), others = g.nodes.filter(function(n) { return !isBetween(n) })
        sel = last && last !== "src" ? last : (others.length ? others[others.length - 1].id : "")
    }
    var s = sel ? nodeById(g, sel) : null
    if (!s) return { node: addSerial(g, "", "corrector"), mixer: null }
    if (isSplitter(s)) return null
    var lay = layout(g, null)
    var sb = lay.nodes[sel]
    var inLink = null
    g.links.forEach(function(l) { if (l.to === sel && (l.port || 0) === 0) inLink = l })
    var M = null, srcId = null
    if (isMixer(s) && s.type === mixType) {
        M = s
        var b0 = inLink ? inLink.from : null
        var b0in = null
        if (b0 && b0 !== "src") g.links.forEach(function(l) { if (l.to === b0 && (l.port || 0) === 0) b0in = l })
        srcId = b0in ? outRef(b0in) : (b0 === "src" ? "src" : null)
    } else {
        srcId = ports(s) ? null : (inLink ? outRef(inLink) : null)
        g.links.forEach(function(l) { if (l.from === sel) { var t = nodeById(g, l.to); if (t && t.type === mixType) M = t } })
    }
    var n = makeNode(g, "corrector")
    var free = function(x, y) {
        var L = layout(g, null)
        for (var id in L.nodes) {
            var b = L.nodes[id]
            if (Math.abs(b.x - x) < NODE_W && Math.abs(b.y - y) < ROW * 0.6) return false
        }
        return true
    }
    if (M) {
        var mb = lay.nodes[M.id]
        // below the lowest node that feeds the mixer
        var maxY = sb.y
        g.links.forEach(function(l) { if (l.to === M.id && lay.nodes[l.from]) maxY = Math.max(maxY, lay.nodes[l.from].y) })
        var anchor = (M === s) ? (inLink && lay.nodes[inLink.from] ? lay.nodes[inLink.from] : null) : sb
        n.x = Math.round(anchor ? anchor.x : mb.x - COL); n.y = Math.round(maxY + ROW)
        g.nodes.push(n)
        if (srcId) g.links.push(makeLink(srcId, n.id, 0))
        g.links.push({ from: n.id, to: M.id, port: g.links.filter(function(l) { return l.to === M.id }).length })
        return { node: n, mixer: M }
    }
    var outs = g.links.filter(function(l) { return l.from === sel })
    n.x = Math.round(sb.x); n.y = Math.round(sb.y + ROW)
    while (!free(n.x, n.y)) n.y += ROW
    g.nodes.push(n)
    var m = makeNode(g, mixType)
    m.x = Math.round(sb.x + sb.w / 2 + 70); m.y = Math.round(sb.y)
    shift(g, descendants(g, sel), 110)
    outs.forEach(function(l) { l.from = m.id })
    g.nodes.push(m)
    g.links.push({ from: sel, to: m.id, port: 0 })
    if (srcId) g.links.push(makeLink(srcId, n.id, 0))
    g.links.push({ from: n.id, to: m.id, port: 1 })
    return { node: n, mixer: m }
}

// A Media node with the picture `path` on top of what goes to Output: into the Layer
// Mixer there, or into a new one. Returns the media node.
function addMedia(g, path) {
    materialize(g)
    var last = lastBeforeOut(g), M = nodeById(g, last)
    if (!M || M.type !== "layer" || M.locked) {
        if (!last) last = "src"
        var lay = layout(g, null), b = lay.nodes[last]
        M = makeNode(g, "layer")
        M.x = Math.round(b ? b.x + b.w / 2 + 90 : COL * 2); M.y = Math.round(b ? b.y : lay.src.y)
        g.nodes.push(M)
        var fed = removeLinksOf(g, function(l) { return l.to === "out" })[0]
        g.links.push(makeLink(fed ? outRef(fed) : last, M.id, 0), makeLink(M.id, "out", 0))
    }
    var n = makeNode(g, "media"), y = M.y
    g.nodes.forEach(function(o) { if (o.id !== M.id && Math.abs(o.x - (M.x - COL)) < NODE_W) y = Math.max(y, o.y) })
    n.params = { location: path }
    n.x = Math.round(M.x - COL); n.y = Math.round(y + ROW)
    g.nodes.push(n)
    g.links.push(makeLink(n.id, M.id, g.links.filter(function(l) { return l.to === M.id }).length))
    return n
}

function morph(g, id, type) {
    var n = nodeById(g, id)
    if (!n || !isMixer(n) || (type !== "layer" && type !== "parallel")) return false
    if (n.type === type) return false
    n.type = type
    n.params = type === "layer" ? { mode: "normal", opacity: 1.0 } : {}
    return true
}

function resetNode(g, id) {
    var n = nodeById(g, id)
    if (!n) return false
    if (n.locked) return "the node is locked"
    if (n.type === "layer") n.params = { mode: "normal", opacity: 1.0 }
    else if (n.type === "lut3d") n.params = { intensity: 1.0 }
    else if (n.type === "media") n.params = { location: n.params.location || "" }
    else if (isBetween(n)) n.params = n.params && n.params.over ? { over: n.params.over } : {}
    else n.params = {}
    return true
}

// The engine's graph rules. "" when fine, else the reason.
function valid(g) {
    var ids = {}
    for (var i = 0; i < g.nodes.length; i++) {
        var n = g.nodes[i]
        if (!n.id || n.id === "src" || n.id === "out" || n.id.indexOf("/") >= 0) return "bad node id " + n.id
        if (ids[n.id]) return "duplicate id " + n.id
        ids[n.id] = n
        if (["corrector", "lut3d", "parallel", "layer", "splitter", "combiner", "media", "between"].indexOf(n.type) < 0) return "bad type"
        if (["parallel", "splitter", "combiner"].indexOf(n.type) >= 0 && n.params && Object.keys(n.params).length) return n.type + " has no params"
        if (n.locked !== undefined && typeof n.locked !== "boolean") return "bad locked"
    }
    var B = betweenOf(g)
    if (B && g.nodes.filter(isBetween).length > 1) return "only one Track Between"
    if (B && (g.links ? g.links.some(function(l) { return l.from === B.id ? l.to !== "out" : l.to === "out" }) : g.nodes[g.nodes.length - 1] !== B))
        return "Track Between has to be the last node before Output"
    var kids = {}, ktaken = {}, km = g.keyMixers || [], kl = g.keyLinks || []
    for (var a = 0; a < km.length; a++) {
        if (!km[a].id || ids[km[a].id] || kids[km[a].id]) return "bad key mixer id " + km[a].id
        kids[km[a].id] = true
    }
    for (var b = 0; b < kl.length; b++) {
        var e = kl[b], kp = e.port || 0, kk = e.to + "#" + kp
        if (!kids[e.from] && (!ids[e.from] || ids[e.from].type !== "corrector")) return "bad key link from " + e.from
        if (e.to !== "out" && !kids[e.to] && (!ids[e.to] || ids[e.to].type !== "corrector" || kp !== 0)) return "bad key link to " + e.to
        if (e.to === "out" && kp !== 0) return "bad key link to out"
        if (ktaken[kk]) return "key input taken " + kk
        ktaken[kk] = true
        if (reaches(g, e.to, e.from)) return "cycle"
    }
    if (!g.links) return ""
    var taken = {}
    for (var j = 0; j < g.links.length; j++) {
        var l = g.links[j], port = l.port || 0
        if (l.from === "out" || l.to === "src") return "bad link end"
        if (l.from === "src" && l.to === "out") return "Source cannot be linked straight to Output"
        if (l.from !== "src" && !ids[l.from]) return "unknown from " + l.from
        if (l.to !== "out" && !ids[l.to]) return "unknown to " + l.to
        if (isMedia(ids[l.to])) return "a Media node has no input"
        if (port < 0 || port >= 256 || port !== Math.floor(port)) return "bad port"
        if (!(l.to !== "out" && ports(ids[l.to])) && port !== 0) return "port on a one-input node"
        if (isCombiner(ids[l.to]) && port > 2) return "bad port"
        if (l.fromPort !== undefined && (!isSplitter(ids[l.from]) || [0, 1, 2].indexOf(l.fromPort) < 0)) return "bad output"
        var k = l.to + "#" + port
        if (taken[k]) return "port taken " + k
        taken[k] = true
    }
    for (var q in ids) if (descendants({ nodes: g.nodes, links: g.links }, q).indexOf(q) >= 0) return "cycle"
    return ""
}

// Tools a node uses (non-neutral params): {wheels, curves, lut}
// "m:0,0;1,1|r:..." in any number format, every channel the identity line
function identityCurves(str) {
    var parts = str.split("|")
    for (var i = 0; i < parts.length; i++) {
        var pts = parts[i].substring(parts[i].indexOf(":") + 1).split(";")
        if (pts.length !== 2) return false
        for (var j = 0; j < 2; j++) {
            var xy = pts[j].split(",")
            if (Math.abs(parseFloat(xy[0]) - j) > 1e-6 || Math.abs(parseFloat(xy[1]) - j) > 1e-6) return false
        }
    }
    return true
}

// The blend modes of the layer mixer ("mode") and of a corrector ("composite-mode").
var BLEND_MODES = ["normal", "add", "subtract", "multiply", "screen", "overlay", "softlight",
                   "hardlight", "difference", "lighten", "darken", "color", "luminosity"]
var BLEND_NAMES = ["Normal", "Add", "Subtract", "Multiply", "Screen", "Overlay", "Soft light", "Hard light",
                   "Difference", "Lighten", "Darken", "Color", "Luminosity"]
function blendParam(n) { return n && n.type === "layer" ? "mode" : "composite-mode" }
function blendOf(n) { return (n && n.params && n.params[blendParam(n)]) || "normal" }
function setBlend(g, id, mode) {
    var n = nodeById(g, id)
    if (!n || (n.type !== "corrector" && n.type !== "layer") || BLEND_MODES.indexOf(mode) < 0) return false
    if (n.locked) return "the node is locked"
    if (blendOf(n) === mode) return false
    var p = {}
    for (var k in (n.params || {})) if (k !== "composite-mode") p[k] = n.params[k]
    if (n.type === "layer" || mode !== "normal") p[blendParam(n)] = mode
    n.params = p
    return true
}

function tools(n) {
    var t = { wheels: false, curves: false, lut: false, mixer: false }
    if (!n) return t
    if (n.type === "lut3d") { t.lut = true; return t }
    if (n.type !== "corrector" || !n.params) return t
    for (var k in n.params) {
        var v = n.params[k]
        if (v && v.kf) {                                         // keyframed: used when any keyframe differs
            var one = n.params[k].kf.some(function(e) { var p = {}; p[k] = e.v; var u = tools({ type: n.type, params: p }); return u.wheels || u.curves })
            if (one) { if (k.indexOf("clip-") === 0) t.curves = true; else if (k.indexOf("mix-") !== 0 && k.indexOf("mono-") !== 0) t.wheels = true }
            continue
        }
        if (k === "lut") { if (typeof v === "string" && v !== "") t.lut = true; continue }
        if (k === "lutIntensity") continue
        if (k === "curve-points") {
            if (typeof v === "string" && v !== "" && !identityCurves(v)) t.curves = true
            continue
        }
        if (typeof v !== "number" || k === "pivot") continue
        if (k.indexOf("mono-") === 0 || k === "mix-lum") continue       // say nothing by themselves
        if (k.indexOf("mix-") === 0) {
            if (Math.abs(v - (/^mix-(r-r|g-g|b-b)$/.test(k) ? 1 : 0)) > 1e-6) t.mixer = true
            continue
        }
        if (k.indexOf("curve-intensity-") === 0) continue        // says nothing without a curve
        if (k.indexOf("clip-") === 0) {                          // Soft Clip: part of the Curves palette
            if (Math.abs(v - (k.indexOf("-soft-") > 0 ? 0 : 50)) > 1e-6) t.curves = true
            continue
        }
        var def = (k.indexOf("gain") === 0 || k === "contrast" || k === "saturation") ? 1 : k === "lum-mix" ? 100 : 0
        if (Math.abs(v - def) > 1e-6) t.wheels = true
    }
    return t
}

// What a grade does, a line for each node that does something (its number and name as in the Colour
// workspace): "01 Sky: Primaries, Curves". effectName(type): the name of an effect.
function describe(g, effectName) {
    var out = []
    ;(g && g.nodes || []).forEach(function(n, i) {
        var t = tools(n), p = n.params || {}, q = p.qualifier, has = []
        function add(yes, what) { if (yes) has.push(what) }
        add(t.wheels, "Primaries"); add(t.mixer, "RGB Mixer"); add(t.curves, "Curves"); add(t.lut, "LUT")
        add(q && (q.mode === "3d" ? q.d3 && (q.d3.strokes || []).some(function(s) { return s.on !== false }) : ["hue", "sat", "lum", "red", "green", "blue"].some(function(k) { return q[k] && q[k].on })), "Qualifier")
        add((p.windows || []).some(function(w) { return w.on }), "Window")
        add(p.objectMask, "Object mask")
        ;(p.fx || []).forEach(function(e) { if (e.enabled !== false) has.push(effectName(e.type)) })
        add(n.type === "media", "Media"); add(n.type === "between", "Track Between")
        add(n.type === "layer", "Layer mixer"); add(n.type === "parallel", "Parallel mixer"); add(blendOf(n) !== "normal", BLEND_NAMES[BLEND_MODES.indexOf(blendOf(n))])
        if (has.length === 0 && !n.label) return
        out.push((i < 9 ? "0" : "") + (i + 1) + (n.label ? " " + n.label : "") + (has.length ? ": " + has.join(", ") : "") + (n.enabled === false ? " (off)" : ""))
    })
    return out.join("\n")
}
