import QtQuick

// UI-first round (2026-12-19): the Qualifier and Window palettes keep their
// values here, per clip + node, for this run only. Nothing reaches the grade,
// the engine or the project file yet - the palettes are wired to the engine in
// a later round, after the layout was reviewed. ES6 Map (not a plain JS
// dictionary: Qt 6.4 crashes after `delete obj[key]` + inserts).
QtObject {
    id: store

    property int revision: 0
    property var nodes: new Map()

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

    readonly property var windowTypes: ["linear", "circle", "polygon", "curve", "gradient"]
    readonly property var windowNames: ({ linear: "Linear", circle: "Circle", polygon: "Polygon", curve: "Curve", gradient: "Gradient" })

    function key(clipId, nodeId) { return clipId + "/" + nodeId }
    function entry(clipId, nodeId) {
        var k = key(clipId, nodeId)
        var e = nodes.get(k)
        if (!e) {
            e = { qualifier: JSON.parse(JSON.stringify(qualifierDefaults)), windows: [], selected: -1 }
            nodes.set(k, e)
        }
        return e
    }
    function bump() { revision++ }

    // ---- qualifier ----
    function qualifier(clipId, nodeId) { revision; return entry(clipId, nodeId).qualifier }
    // path: "mode", "hue.center", "finesse.blurRadius" ...
    function setQualifier(clipId, nodeId, path, value) {
        var q = entry(clipId, nodeId).qualifier
        var parts = path.split(".")
        var o = q
        for (var i = 0; i < parts.length - 1; i++) o = o[parts[i]]
        o[parts[parts.length - 1]] = value
        bump()
    }
    function resetQualifierRow(clipId, nodeId, row) {
        entry(clipId, nodeId).qualifier[row] = JSON.parse(JSON.stringify(qualifierDefaults[row]))
        bump()
    }
    function resetQualifier(clipId, nodeId) {
        var e = entry(clipId, nodeId)
        var mode = e.qualifier.mode
        e.qualifier = JSON.parse(JSON.stringify(qualifierDefaults))
        e.qualifier.mode = mode
        bump()
    }
    // a node "has" a qualifier once any of its ranges is switched on
    function qualifierActive(clipId, nodeId) {
        revision
        var e = nodes.get(key(clipId, nodeId))
        if (!e) return false
        var q = e.qualifier
        return q.hue.on || q.sat.on || q.lum.on || q.red.on || q.green.on || q.blue.on
    }

    // ---- windows ----
    function windowDefaults(type) {
        var w = { type: type, on: true, invert: false, size: 50, aspect: 50, pan: 50, tilt: 50, rotate: 0,
                  opacity: 100, soft1: type === "gradient" ? 25 : 5, soft2: 0, soft3: 0, soft4: 0, inside: 0, outside: 0 }
        // polygon / curve: their own points (picture-relative 0..1, before pan/tilt/size)
        if (type === "polygon") w.points = [[-0.5, -0.5], [0.5, -0.5], [0.5, 0.5], [-0.5, 0.5]]
        if (type === "curve") w.points = [[0, -0.55], [0.5, -0.1], [0.3, 0.5], [-0.35, 0.45], [-0.5, -0.15]]
        return w
    }
    function windows(clipId, nodeId) { revision; return entry(clipId, nodeId).windows }
    function selectedWindow(clipId, nodeId) { revision; return entry(clipId, nodeId).selected }
    function addWindow(clipId, nodeId, type) {
        var e = entry(clipId, nodeId)
        var w = windowDefaults(type)
        var n = 1
        for (var i = 0; i < e.windows.length; i++) if (e.windows[i].type === type) n++
        w.name = windowNames[type] + " " + n
        e.windows.push(w)
        e.selected = e.windows.length - 1
        bump()
        return e.selected
    }
    function deleteWindow(clipId, nodeId) {
        var e = entry(clipId, nodeId)
        if (e.selected < 0 || e.selected >= e.windows.length) return
        e.windows.splice(e.selected, 1)
        e.selected = Math.min(e.selected, e.windows.length - 1)
        bump()
    }
    function selectWindow(clipId, nodeId, i) { entry(clipId, nodeId).selected = i; bump() }
    function setWindow(clipId, nodeId, i, prop, value) {
        var e = entry(clipId, nodeId)
        if (i < 0 || i >= e.windows.length) return
        e.windows[i][prop] = value
        bump()
    }
    function windowsActive(clipId, nodeId) {
        revision
        var e = nodes.get(key(clipId, nodeId))
        if (!e) return false
        for (var i = 0; i < e.windows.length; i++) if (e.windows[i].on) return true
        return false
    }
}
