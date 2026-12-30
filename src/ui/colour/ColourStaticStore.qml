import QtQuick
import "GradeGraph.js" as GG
import "KeyGraph.js" as KG
import "GradeKeys.js" as GK
import "../components/PictureEffects.js" as PE

// The Qualifier / Window / Key palettes' values of a corrector node. They live in
// the clip's grade (node params "qualifier" / "windows" / "key", the engine's matte:
// src/core/gl/gstgradegraphcommon.h GgMatte, gstgradekeycommon.h GgKey) - saved with the project, undo
// like every grade edit. Palette-only state (picker tool, Matte Finesse page,
// the selected window) stays here, per clip + node, for this run.
// Edits are staged: a run of changes to one node (a drag) is shown live
// (timelineEngine.setClipGradeLive) and written as ONE undo step once the
// changes stop for a moment, on a node / clip switch, or before an undo.
// The key graph (Key Mixers, key links) is edited here too. ES6 Map (not a plain JS
// dictionary: Qt 6.4 crashes after `delete obj[key]` + inserts).
QtObject {
    id: store

    property var timelinePanel: null
    property var timelineEngine: null
    property int localRev: 0
    readonly property int revision: localRev + (timelinePanel ? timelinePanel.effectsRevision : 0)
    // Keyframes (GradeKeyframes): values are read at the playhead's moment and a
    // change is written into the track's keyframes (GradeKeys.write)
    property var keys: null
    readonly property bool animated: {
        timelinePanel ? timelinePanel.effectsRevision : 0
        return !!keys && keys.clipId !== "" && GK.has(timelinePanel.clipGrade(keys.clipId))
    }
    property Connections clock: Connections {
        target: store.animated ? store.keys : null
        function onTimeChanged() {
            if (store.pending && Math.abs(store.pending.when.t - store.keys.time) > store.keys.eps
                && !store.timelineEngine.playing) store.flush()
            store.bump()
        }
    }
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
        // 3D: the colours picked by lines on the picture (src/core/gl/gstgradeq3.h);
        // strokes: [{on, sub, colors: [[r, g, b], ...] 0..1, points: [[x, y], ...]}]
        d3: { kind: "flat", tol: 20, soft: 20, adaptive: true, x: 0, y: 0, angle: 0, low: 20, high: 20, lsoft: 20, hsoft: 20, strokes: [] },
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
            if (g.nodes[i].id === nodeId) return g.nodes[i].type === "corrector" || g.nodes[i].type === "between" ? g.nodes[i] : null
        return null
    }
    function savedParam(clipId, nodeId, name) {
        var n = gradeNode(clipId, nodeId)
        var v = n && n.params ? n.params[name] : undefined
        return keys && clipId === keys.clipId && GK.has(v) ? GK.resolve(v, keys.time) : v
    }

    // ---- staged edits (one node at a time) ----
    property var pending: null     // {clipId, nodeId, key, qualifier, windows, nodeKey, label}
    property Timer commitTimer: Timer { interval: 450; onTriggered: { if (store.held) restart(); else store.flush() } }
    property bool held: false      // a line is being drawn: it is one step, however long it takes
    property LiveRefresh refresher: LiveRefresh { engine: store.timelineEngine }
    function stage(clipId, nodeId, changes, label, now) {
        if (!gradeNode(clipId, nodeId)) return false
        var k = key(clipId, nodeId)
        if (pending && pending.key !== k) flush()
        if (!pending) pending = { clipId: clipId, nodeId: nodeId, key: k,
                                  when: keys ? keys.when(nodeId) : { t: 0, eps: 0.01, start: 0 } }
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
            var change = {}
            if (p.qualifier !== undefined) change.qualifier = forGrade(p.qualifier)
            if (p.windows !== undefined) {
                change.windows = p.windows
                if (g.nodes[i].params.windows) ownSides(g.nodes[i].params.windows)
            }
            if (p.nodeKey !== undefined) change.key = p.nodeKey
            if (p.fx !== undefined) change.fx = p.fx
            if (p.objectMask === null) delete g.nodes[i].params.objectMask
            else if (p.objectMask !== undefined) g.nodes[i].params.objectMask = p.objectMask
            if (p.deletedWindow !== undefined && g.nodes[i].params.windows) g.nodes[i].params.windows.splice(p.deletedWindow, 1)
            g.nodes[i].params = GK.write(g.nodes[i].params, change, p.when, { qualifier: qualifierDefaults, key: keyDefaults,
                                             fx: (p.fx || []).map(function(e) { return { params: PE.defaults(e.type) } }) })
            if (p.nodeKey !== undefined) {              // only what differs from Resolve's neutral values
                var nk = {}, full = g.nodes[i].params.key
                for (var f in full) if (full[f] !== keyDefaults[f]) nk[f] = full[f]
                if (Object.keys(nk).length) g.nodes[i].params.key = nk
                else delete g.nodes[i].params.key
            }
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
    // Drops the staged edit: the picture goes back to what is stored.
    function cancel() {
        commitTimer.stop()
        if (!pending) return
        var id = pending.clipId
        pending = null
        timelineEngine.setClipGradeLive(id, JSON.stringify(timelinePanel.clipGrade(id)))
        bump()
        refresher.flush()
    }
    // the qualifier as saved: no palette-only fields
    function forGrade(q) {
        var o = {}
        for (var k in q) if (uiOnly.indexOf(k) < 0 && (k !== "d3" || q.mode === "3d" || q.d3.strokes.length)) o[k] = copy(q[k])
        return o
    }

    // ---- object mask (MaskTask.qml) ----
    function objectMask(clipId, nodeId) {
        revision
        if (pending && pending.key === key(clipId, nodeId) && pending.objectMask !== undefined) return pending.objectMask
        var n = gradeNode(clipId, nodeId)
        return n && n.params && n.params.objectMask || null
    }

    // ---- effects (params.fx: [{type, enabled, params}], run in order before the node's corrections) ----
    function effects(clipId, nodeId) {
        revision
        var list = pending && pending.key === key(clipId, nodeId) && pending.fx !== undefined ? pending.fx : savedParam(clipId, nodeId, "fx")
        return (list || []).map(function(e) {
            return { type: e.type, enabled: e.enabled !== false, params: Object.assign(PE.defaults(e.type), copy(e.params || {})) }
        })
    }
    function selectedEffect(clipId, nodeId) {
        revision
        var s = entry(clipId, nodeId).effect, n = effects(clipId, nodeId).length
        return Math.min(s === undefined ? 0 : s, n - 1)
    }
    function selectEffect(clipId, nodeId, i) { entry(clipId, nodeId).effect = i; bump() }
    function effectsActive(clipId, nodeId) { return effects(clipId, nodeId).some(function(e) { return e.enabled }) }
    function setEffectValue(clipId, nodeId, i, name, value) {
        var list = effects(clipId, nodeId)
        if (i < 0 || i >= list.length) return
        list[i].params[name] = value
        stage(clipId, nodeId, { fx: list }, "Adjust " + PE.name(list[i].type), false)
    }
    // The list itself changes: one undo step on what is stored, so every effect keeps its keyframes.
    // fn(list) -> the effect to select, or false = nothing to do
    function editEffects(clipId, nodeId, label, fn) {
        flush()
        if (!gradeNode(clipId, nodeId) || timelinePanel.isClipLocked(clipId)) return false
        var g = copy(timelinePanel.clipGrade(clipId))
        var n = g.nodes.filter(function(x) { return x.id === nodeId })[0]
        if (n.locked) return false
        if (!n.params) n.params = {}
        var list = n.params.fx || [], sel = fn(list)
        if (sel === false) return false
        if (list.length) n.params.fx = list
        else delete n.params.fx
        entry(clipId, nodeId).effect = sel
        timelinePanel.setClipGrade(clipId, g, label)
        bump()
        refresher.flush()
        return true
    }
    function addEffect(clipId, nodeId, type) {
        return editEffects(clipId, nodeId, "Add " + PE.name(type), function(l) { l.push({ type: type, enabled: true, params: PE.defaults(type) }); return l.length - 1 })
    }
    function removeEffect(clipId, nodeId, i) {
        var e = effects(clipId, nodeId)[i]
        return !!e && editEffects(clipId, nodeId, "Remove " + PE.name(e.type), function(l) { l.splice(i, 1); return Math.max(0, Math.min(i, l.length - 1)) })
    }
    function toggleEffect(clipId, nodeId, i) {
        var e = effects(clipId, nodeId)[i]
        return !!e && editEffects(clipId, nodeId, (e.enabled ? "Switch off " : "Switch on ") + PE.name(e.type), function(l) { l[i].enabled = !e.enabled; return i })
    }
    function moveEffect(clipId, nodeId, i, by) {
        return editEffects(clipId, nodeId, "Reorder effects", function(l) {
            if (i < 0 || i >= l.length || i + by < 0 || i + by >= l.length) return false
            l.splice(i + by, 0, l.splice(i, 1)[0])
            return i + by
        })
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
            if (saved.d3) for (var d in saved.d3) q.d3[d] = saved.d3[d]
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
    function applyQualifier(clipId, nodeId, q, live) {
        var cur = qualifier(clipId, nodeId)
        rows.forEach(function(k) { if (q[k]) cur[k] = copy(q[k]) })
        if (q.d3) cur.d3 = copy(q.d3)
        stage(clipId, nodeId, { qualifier: cur }, "Qualifier picker", !live)
    }
    // 3D: one line of the list: patch {on} or null = removed
    function setStroke(clipId, nodeId, index, patch) {
        var q = qualifier(clipId, nodeId)
        if (index < 0 || index >= q.d3.strokes.length) return
        q.d3.strokes = copy(q.d3.strokes)
        if (patch) for (var k in patch) q.d3.strokes[index][k] = patch[k]
        else q.d3.strokes.splice(index, 1)
        stage(clipId, nodeId, { qualifier: q }, patch ? "Switch a picked colour" : "Remove a picked colour", true)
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
        if (q.mode === "3d") return q.d3.strokes.some(function(s) { return s.on !== false && !s.sub })
        return q.hue.on || q.sat.on || q.lum.on || q.red.on || q.green.on || q.blue.on
    }

    // ---- windows ----
    function windowDefaults(type) {
        var w = { type: type, on: true, invert: false, size: 50, aspect: 50, pan: 50, tilt: 50, rotate: 0,
                  opacity: 100, soft1: type === "gradient" ? 25 : 5, soft2: 5, soft3: 5, soft4: 5, inside: 0, outside: 5,
                  softSides: true }
        // polygon / curve: their own points (relative to the window box, before pan/tilt/size)
        if (type === "polygon") w.points = [[-0.5, -0.5], [0.5, -0.5], [0.5, 0.5], [-0.5, 0.5]]
        if (type === "curve") w.points = [[0, -0.55], [0.5, -0.1], [0.3, 0.5], [-0.35, 0.45], [-0.5, -0.15]]
        return w
    }
    // Windows made before 2026-12-26 (no softSides): Soft 1 went all around. Their look stays: it is
    // copied to the other sides, with its keyframes.
    function ownSides(ws) {
        for (var i = 0; i < ws.length; i++) {
            var w = ws[i]
            if (w.softSides) continue
            var s = w.soft1 === undefined ? 0 : w.soft1
            w.soft2 = copy(s); w.soft3 = copy(s); w.soft4 = copy(s); w.outside = copy(s); w.inside = 0
            w.softSides = true
        }
        return ws
    }
    function windows(clipId, nodeId) {
        revision
        var k = key(clipId, nodeId)
        var w = pending && pending.key === k && pending.windows !== undefined ? pending.windows
              : savedParam(clipId, nodeId, "windows")
        return w ? ownSides(copy(w)) : []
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
        if (!stage(clipId, nodeId, { windows: ws, deletedWindow: e.selected }, "Delete " + name, true)) return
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

    // ---- key graph: Key Mixer nodes + blue key links (the grade's keyMixers / keyLinks) ----
    function keyGraph(clipId) {
        revision
        var g = timelinePanel && clipId ? timelinePanel.clipGrade(clipId) : null
        if (!g) return { mixers: [], links: [] }
        return { links: g.keyLinks || [], mixers: (g.keyMixers || []).map(function(m) {
            var ins = (m.params && m.params.inputs) || []
            return { id: m.id, x: m.x || 0, y: m.y || 0, inputs: Math.max(2, ins.length), modes: ins }
        }) }
    }
    // One change of the key graph = one undo step. fn(g) changes a copy of the grade and returns
    // true, or the reason it did not. "" when written, else the reason.
    function keyEdit(clipId, label, fn) {
        flush()
        var g = timelinePanel && clipId ? copy(timelinePanel.clipGrade(clipId)) : null
        if (!g) return "the clip has no nodes"
        if (timelinePanel.isClipLocked(clipId)) return "the track is locked"
        if (!g.keyMixers) g.keyMixers = []
        if (!g.keyLinks) g.keyLinks = []
        var r = fn(g)
        if (r !== true) return r || "no change"
        var why = GG.valid(g)
        if (why !== "") return why
        if (!g.keyMixers.length) delete g.keyMixers
        if (!g.keyLinks.length) delete g.keyLinks
        timelinePanel.setClipGrade(clipId, g, label)
        bump()
        return ""
    }
    function mixerOf(g, id) {
        for (var i = 0; i < g.keyMixers.length; i++) if (g.keyMixers[i].id === id) return g.keyMixers[i]
        return null
    }
    // the mixer's inputs, at least n of them
    function mixerInputs(m, n) {
        if (!m.params) m.params = {}
        if (!m.params.inputs) m.params.inputs = []
        while (m.params.inputs.length < n) m.params.inputs.push({ mode: "add" })
        return m.params.inputs
    }
    function addKeyMixer(clipId, x, y) {
        var id = ""
        var why = keyEdit(clipId, "Add Key Mixer", function(g) {
            var max = 0
            g.keyMixers.forEach(function(m) { var n = /^km(\d+)$/.exec(m.id); if (n) max = Math.max(max, parseInt(n[1])) })
            id = "km" + (max + 1)
            var m = { id: id, x: Math.round(x), y: Math.round(y) }
            mixerInputs(m, 2)
            g.keyMixers.push(m)
            return true
        })
        return why === "" ? id : ""
    }
    function moveKeyMixer(clipId, id, x, y) {
        return keyEdit(clipId, "Move Key Mixer", function(g) {
            var m = mixerOf(g, id)
            if (!m) return false
            m.x = Math.round(x); m.y = Math.round(y)
            return true
        })
    }
    function keyMixerInputs(clipId, id, delta) {
        return keyEdit(clipId, delta > 0 ? "Add key input" : "Remove key input", function(g) {
            var m = mixerOf(g, id)
            if (!m) return false
            var used = 0
            g.keyLinks.forEach(function(l) { if (l.to === id) used = Math.max(used, (l.port || 0) + 1) })
            var ins = mixerInputs(m, 2), n = Math.max(2, used, ins.length + delta)
            if (n === ins.length) return false
            mixerInputs(m, n)
            ins.length = n
            return true
        })
    }
    // how an input joins the ones above it: mode add | subtract | intersect, invert
    function setKeyMixerInput(clipId, id, port, prop, value) {
        return keyEdit(clipId, "Key Mixer input", function(g) {
            var m = mixerOf(g, id)
            if (!m) return false
            mixerInputs(m, port + 1)[port][prop] = value
            return true
        })
    }
    function removeKeyMixer(clipId, id) {
        return keyEdit(clipId, "Delete Key Mixer", function(g) {
            g.keyMixers = g.keyMixers.filter(function(m) { return m.id !== id })
            g.keyLinks = g.keyLinks.filter(function(l) { return l.from !== id && l.to !== id })
            return true
        })
    }
    // Why from -> to is not possible, "" when it is (a key loop may also run over the picture's links)
    function keyLinkProblem(clipId, from, to) {
        var g = timelinePanel && clipId ? timelinePanel.clipGrade(clipId) : null
        var t = g ? GG.nodeById(g, to) : null
        if (from === to) return "A node cannot key itself"
        if (t && t.locked) return "The node is locked"
        return g && GG.wouldCycle(g, from, to) ? "A key link may not create a cycle" : ""
    }
    // one link per key input: a new one into the same input replaces the old.
    // moved: the link (its key) this one was picked up from.
    function addKeyLink(clipId, from, to, port, moved) {
        if (keyLinkProblem(clipId, from, to) !== "") return "refused"
        return keyEdit(clipId, moved ? "Move key link" : "Link keys", function(g) {
            g.keyLinks = g.keyLinks.filter(function(l) {
                return !(l.to === to && (l.port || 0) === (port || 0)) && (!moved || KG.linkKey(l) !== moved)
            })
            g.keyLinks.push({ from: from, to: to, port: port || 0 })
            var m = mixerOf(g, to)
            if (m) mixerInputs(m, (port || 0) + 1)
            return true
        })
    }
    function removeKeyLink(clipId, key) {
        return keyEdit(clipId, "Remove key link", function(g) {
            var n = g.keyLinks.length
            g.keyLinks = g.keyLinks.filter(function(l) { return KG.linkKey(l) !== key })
            return g.keyLinks.length < n
        })
    }
    // Key palette values of a corrector node (Resolve: Key Input / Key Output / Qualifier), its
    // "key" param; the Qualifier's invert is the Qualifier palette's
    readonly property var keyDefaults: ({ inGain: 1, inOffset: 0, inBlurR: 0, inBlurHV: 0, inInvert: false, inMask: false,
                                          outGain: 1, outOffset: 0, qualGain: 1, qualOffset: 0, qualMask: false })
    function nodeKey(clipId, nodeId) {
        var saved = pending && pending.key === key(clipId, nodeId) && pending.nodeKey !== undefined ? pending.nodeKey
                  : savedParam(clipId, nodeId, "key")
        var k = copy(keyDefaults)
        if (saved) for (var f in saved) k[f] = saved[f]
        return k
    }
    function keyParams(clipId, nodeId) {
        revision
        var k = nodeKey(clipId, nodeId)
        k.qualInvert = qualifier(clipId, nodeId).invert
        return k
    }
    function setKey(clipId, nodeId, prop, value) {
        if (prop === "qualInvert") { setQualifier(clipId, nodeId, "invert", value); return }
        var k = nodeKey(clipId, nodeId)
        k[prop] = value
        stage(clipId, nodeId, { nodeKey: k }, "Adjust key", typeof value !== "number")
    }
    function resetKey(clipId, nodeId) {
        flush()
        stage(clipId, nodeId, { nodeKey: copy(keyDefaults) }, "Reset key", true)
    }
    function hasKeyInput(clipId, nodeId) {
        return keyGraph(clipId).links.some(function(l) { return l.to === nodeId })
    }
}
