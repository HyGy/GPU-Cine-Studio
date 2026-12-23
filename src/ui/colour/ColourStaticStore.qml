import QtQuick

// The Qualifier / Window palettes' values of a corrector node. They live in
// the clip's grade (node params "qualifier" / "windows", the engine's matte:
// src/core/gl/gstgradegraphcommon.h GgMatte) - saved with the project, undo
// like every grade edit. Palette-only state (picker tool, Matte Finesse page,
// the selected window) stays here, per clip + node, for this run.
// Edits are staged: a run of changes to one node (a drag) is shown live
// (timelineEngine.setClipGradeLive) and written as ONE undo step once the
// changes stop for a moment, on a node / clip switch, or before an undo.
// The key graph below is still UI-only (later round). ES6 Map (not a plain JS
// dictionary: Qt 6.4 crashes after `delete obj[key]` + inserts).
QtObject {
    id: store

    property var timelinePanel: null
    property var timelineEngine: null
    property int localRev: 0
    readonly property int revision: localRev + (timelinePanel ? timelinePanel.effectsRevision : 0)
    property var nodes: new Map()          // clip/node -> palette-only state

    // Resolve's display scales (0..100, 50 = neutral where Resolve shows 50)
    readonly property var qualifierDefaults: ({
        mode: "hsl",                 // hsl | rgb | lum | 3d
        tool: "picker",              // picker | pickerMinus | pickerPlus | featherMinus | featherPlus
        invert: false,
        hue: { on: false, center: 0, width: 0, soft: 0, sym: 0 },
        sat: { on: false, low: 0, high: 0, lsoft: 0, hsoft: 0 },
        lum: { on: false, low: 0, high: 0, lsoft: 0, hsoft: 0 },
        red: { on: false, low: 0, high: 100, lsoft: 0, hsoft: 0 },
        green: { on: false, low: 0, high: 100, lsoft: 0, hsoft: 0 },
        blue: { on: false, low: 0, high: 100, lsoft: 0, hsoft: 0 },
        finessePage: 1,
        finesse: { preFilter: 0, cleanBlack: 0, cleanWhite: 0, blackClip: 0, whiteClip: 100, blurRadius: 0,
                   inOutRatio: 0, denoise: 0, morph: "shrink", radius: 0, iterations: 1,
                   shadow: 100, midtone: 100, highlight: 100, postFilter: 0 }
    })
    readonly property var uiOnly: ["tool", "finessePage"]
    readonly property var rows: ["hue", "sat", "lum", "red", "green", "blue"]

    readonly property var windowTypes: ["linear", "circle", "polygon", "curve", "gradient"]
    readonly property var windowNames: ({ linear: "Linear", circle: "Circle", polygon: "Polygon", curve: "Curve", gradient: "Gradient" })

    function key(clipId, nodeId) { return clipId + "/" + nodeId }
    function entry(clipId, nodeId) {
        var k = key(clipId, nodeId)
        var e = nodes.get(k)
        if (!e) {
            e = { tool: "picker", finessePage: 1, selected: -1 }
            nodes.set(k, e)
        }
        return e
    }
    function bump() { localRev++ }
    function copy(v) { return v === undefined ? undefined : JSON.parse(JSON.stringify(v)) }

    // ---- the grade node ----
    function gradeNode(clipId, nodeId) {
        if (!timelinePanel || !clipId || !nodeId) return null
        var g = timelinePanel.clipGrade(clipId)
        if (!g) return null
        for (var i = 0; i < g.nodes.length; i++)
            if (g.nodes[i].id === nodeId) return g.nodes[i].type === "corrector" ? g.nodes[i] : null
        return null
    }
    function savedParam(clipId, nodeId, name) {
        var n = gradeNode(clipId, nodeId)
        return n && n.params ? n.params[name] : undefined
    }

    // ---- staged edits (one node at a time) ----
    property var pending: null     // {clipId, nodeId, key, qualifier, windows, label}
    property Timer commitTimer: Timer { interval: 450; onTriggered: store.flush() }
    property LiveRefresh refresher: LiveRefresh { engine: store.timelineEngine }
    function stage(clipId, nodeId, changes, label, now) {
        if (!gradeNode(clipId, nodeId)) return false
        var k = key(clipId, nodeId)
        if (pending && pending.key !== k) flush()
        if (!pending) pending = { clipId: clipId, nodeId: nodeId, key: k }
        for (var c in changes) pending[c] = changes[c]
        pending.label = label
        bump()
        if (now) { flush(); return true }
        pushLive()
        commitTimer.restart()
        return true
    }
    function gradeWith(p) {
        if (timelinePanel.isClipLocked(p.clipId)) return null
        var g = copy(timelinePanel.clipGrade(p.clipId))
        if (!g) return null
        for (var i = 0; i < g.nodes.length; i++) {
            if (g.nodes[i].id !== p.nodeId) continue
            if (g.nodes[i].locked) return null
            if (!g.nodes[i].params) g.nodes[i].params = {}
            if (p.qualifier !== undefined) g.nodes[i].params.qualifier = forGrade(p.qualifier)
            if (p.windows !== undefined) g.nodes[i].params.windows = p.windows
            return g
        }
        return null
    }
    function pushLive() {
        if (!pending || !timelineEngine) return
        var g = gradeWith(pending)
        if (!g) return
        timelineEngine.setClipGradeLive(pending.clipId, JSON.stringify(g))
        refresher.request()
    }
    // Writes the staged edit (one undo step). Called by the idle timer, on a
    // node / clip switch and before undo / redo.
    function flush() {
        commitTimer.stop()
        if (!pending) return
        var p = pending
        pending = null
        var g = gradeWith(p)
        if (g) timelinePanel.setClipGrade(p.clipId, g, p.label || "Adjust qualifier / window")
        bump()
        refresher.flush()
    }
    // the qualifier as saved: no palette-only fields
    function forGrade(q) {
        var o = {}
        for (var k in q) if (uiOnly.indexOf(k) < 0) o[k] = copy(q[k])
        return o
    }

    // ---- qualifier ----
    function qualifier(clipId, nodeId) {
        revision
        var k = key(clipId, nodeId)
        var saved = pending && pending.key === k && pending.qualifier !== undefined ? pending.qualifier
                  : savedParam(clipId, nodeId, "qualifier")
        var q = copy(qualifierDefaults)
        if (saved) {
            if (saved.mode) q.mode = saved.mode
            q.invert = saved.invert === true
            rows.forEach(function(r) { if (saved[r]) for (var f in saved[r]) q[r][f] = saved[r][f] })
            if (saved.finesse) for (var f in saved.finesse) q.finesse[f] = saved.finesse[f]
        }
        var e = entry(clipId, nodeId)
        q.tool = e.tool
        q.finessePage = e.finessePage
        return q
    }
    // path: "mode", "hue.center", "finesse.blurRadius" ...
    function setQualifier(clipId, nodeId, path, value) {
        if (uiOnly.indexOf(path) >= 0) { entry(clipId, nodeId)[path] = value; bump(); return }
        var q = qualifier(clipId, nodeId)
        var parts = path.split(".")
        var o = q
        for (var i = 0; i < parts.length - 1; i++) o = o[parts[i]]
        o[parts[parts.length - 1]] = value
        // a mode switch or a toggle is a step of its own; values coalesce
        var discrete = typeof value !== "number"
        stage(clipId, nodeId, { qualifier: q }, "Adjust qualifier", discrete)
    }
    // the picker's result (ColourMatte.pick): the ranges it returns replace the node's
    function applyQualifier(clipId, nodeId, q) {
        var cur = qualifier(clipId, nodeId)
        rows.forEach(function(k) { if (q[k]) cur[k] = copy(q[k]) })
        stage(clipId, nodeId, { qualifier: cur }, "Qualifier picker", true)
    }
    function resetQualifierRow(clipId, nodeId, row) {
        var q = qualifier(clipId, nodeId)
        q[row] = copy(qualifierDefaults[row])
        stage(clipId, nodeId, { qualifier: q }, "Reset qualifier " + row, true)
    }
    function resetQualifier(clipId, nodeId) {
        var q = qualifier(clipId, nodeId)
        var mode = q.mode
        q = copy(qualifierDefaults)
        q.mode = mode
        stage(clipId, nodeId, { qualifier: q }, "Reset qualifier", true)
    }
    // a node "has" a qualifier once any of its ranges is switched on
    function qualifierActive(clipId, nodeId) {
        revision
        var q = qualifier(clipId, nodeId)
        return q.hue.on || q.sat.on || q.lum.on || q.red.on || q.green.on || q.blue.on
    }

    // ---- windows ----
    function windowDefaults(type) {
        var w = { type: type, on: true, invert: false, size: 50, aspect: 50, pan: 50, tilt: 50, rotate: 0,
                  opacity: 100, soft1: type === "gradient" ? 25 : 5, soft2: 0, soft3: 0, soft4: 0, inside: 0, outside: 0 }
        // polygon / curve: their own points (relative to the window box, before pan/tilt/size)
        if (type === "polygon") w.points = [[-0.5, -0.5], [0.5, -0.5], [0.5, 0.5], [-0.5, 0.5]]
        if (type === "curve") w.points = [[0, -0.55], [0.5, -0.1], [0.3, 0.5], [-0.35, 0.45], [-0.5, -0.15]]
        return w
    }
    function windows(clipId, nodeId) {
        revision
        var k = key(clipId, nodeId)
        var w = pending && pending.key === k && pending.windows !== undefined ? pending.windows
              : savedParam(clipId, nodeId, "windows")
        return w ? copy(w) : []
    }
    function selectedWindow(clipId, nodeId) {
        revision
        var n = windows(clipId, nodeId).length
        return Math.min(entry(clipId, nodeId).selected, n - 1)
    }
    function addWindow(clipId, nodeId, type) {
        var ws = windows(clipId, nodeId)
        var w = windowDefaults(type)
        var n = 1
        for (var i = 0; i < ws.length; i++) if (ws[i].type === type) n++
        w.name = windowNames[type] + " " + n
        ws.push(w)
        if (!stage(clipId, nodeId, { windows: ws }, "Add " + w.name, true)) return -1
        entry(clipId, nodeId).selected = ws.length - 1
        bump()
        return ws.length - 1
    }
    function deleteWindow(clipId, nodeId) {
        var ws = windows(clipId, nodeId)
        var e = entry(clipId, nodeId)
        if (e.selected < 0 || e.selected >= ws.length) return
        var name = ws[e.selected].name || "window"
        ws.splice(e.selected, 1)
        if (!stage(clipId, nodeId, { windows: ws }, "Delete " + name, true)) return
        e.selected = Math.min(e.selected, ws.length - 1)
        bump()
    }
    function selectWindow(clipId, nodeId, i) { entry(clipId, nodeId).selected = i; bump() }
    function setWindow(clipId, nodeId, i, prop, value) {
        var ws = windows(clipId, nodeId)
        if (i < 0 || i >= ws.length) return
        ws[i][prop] = value
        var discrete = typeof value === "boolean"
        stage(clipId, nodeId, { windows: ws }, "Adjust " + (ws[i].name || "window"), discrete)
    }
    function windowsActive(clipId, nodeId) {
        revision
        var ws = windows(clipId, nodeId)
        for (var i = 0; i < ws.length; i++) if (ws[i].on) return true
        return false
    }

    // ---- key graph (per clip): Key Mixer nodes + blue key links ----
    property var keyGraphs: new Map()
    function keyGraph(clipId) {
        revision
        var g = keyGraphs.get(clipId)
        if (!g) { g = { mixers: [], links: [], next: 1 }; keyGraphs.set(clipId, g) }
        return g
    }
    function addKeyMixer(clipId, x, y) {
        var g = keyGraph(clipId)
        var id = "km" + g.next++
        g.mixers.push({ id: id, x: x, y: y, inputs: 2 })
        bump()
        return id
    }
    function moveKeyMixer(clipId, id, x, y) {
        var g = keyGraph(clipId)
        g.mixers.forEach(function(m) { if (m.id === id) { m.x = x; m.y = y } })
        bump()
    }
    function keyMixerInputs(clipId, id, delta) {
        var g = keyGraph(clipId)
        g.mixers.forEach(function(m) {
            if (m.id !== id) return
            var used = 0
            g.links.forEach(function(l) { if (l.to === id) used = Math.max(used, (l.port || 0) + 1) })
            m.inputs = Math.max(2, used, (m.inputs || 2) + delta)
        })
        bump()
    }
    function removeKeyMixer(clipId, id) {
        var g = keyGraph(clipId)
        g.mixers = g.mixers.filter(function(m) { return m.id !== id })
        g.links = g.links.filter(function(l) { return l.from !== id && l.to !== id })
        bump()
    }
    // one link per key input: a new one into the same input replaces the old
    function addKeyLink(clipId, from, to, port) {
        var g = keyGraph(clipId)
        g.links = g.links.filter(function(l) { return !(l.to === to && (l.port || 0) === (port || 0)) })
        g.links.push({ from: from, to: to, port: port || 0 })
        bump()
    }
    function removeKeyLink(clipId, key) {
        var g = keyGraph(clipId)
        g.links = g.links.filter(function(l) { return (l.from + "~" + l.to + "#" + (l.port || 0)) !== key })
        bump()
    }
    // Key palette values of a corrector node (Resolve: Key Input / Key Output / Qualifier)
    readonly property var keyDefaults: ({ inGain: 1, inOffset: 0, inBlurR: 0, inBlurHV: 0, inInvert: false, inMask: false,
                                          outGain: 1, outOffset: 0, qualGain: 1, qualOffset: 0, qualInvert: false, qualMask: false })
    function keyParams(clipId, nodeId) {
        revision
        var e = entry(clipId, nodeId)
        if (!e.key) e.key = JSON.parse(JSON.stringify(keyDefaults))
        return e.key
    }
    function setKey(clipId, nodeId, prop, value) { keyParams(clipId, nodeId)[prop] = value; bump() }
    function hasKeyInput(clipId, nodeId) {
        revision
        var g = keyGraphs.get(clipId)
        if (!g) return false
        for (var i = 0; i < g.links.length; i++) if (g.links[i].to === nodeId) return true
        return false
    }

}
