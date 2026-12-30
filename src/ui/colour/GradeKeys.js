.pragma library
.import "../components/PictureEffects.js" as PE
// Keyframes inside a grade node's params (Colour tab). Any number may be
// {kf: [{t, v[, hold]}, ...]}: t = the clip's MEDIA time (s), linear in between,
// hold = the value stays until the next keyframe (Resolve's static keyframe).
// The engine reads the same form (src/core/gl/gstgradegraphcommon.h); the C++
// twin of the maths is src/core/GradeKeys.cpp.
//
// Keyframes are worked with per TRACK, like in Resolve: "color" (the node's own
// numbers), "qualifier", "window:<index>", "fx:<index>" (an effect) and "key". A track's keyframe at t is
// the keyframe of every number in it that changes. Switches, modes, curve
// points, window points and the 3D qualifier's strokes are constant over the clip.

function isKf(v) { return !!v && typeof v === "object" && Array.isArray(v.kf) }

function has(v) {
    if (!v || typeof v !== "object") return false
    if (isKf(v)) return true
    for (var k in v) if (has(v[k])) return true
    return false
}

function sorted(v) { return v.kf.slice().sort(function(a, b) { return a.t - b.t }) }

function at(v, t) {
    if (!isKf(v)) return v
    var k = sorted(v)
    if (!k.length) return 0
    if (t <= k[0].t) return k[0].v
    var i = k.length - 1
    while (i > 0 && t + 0.0005 < k[i].t) i--
    if (i === k.length - 1 || k[i].hold || t <= k[i].t) return k[i].v
    return k[i].v + (k[i + 1].v - k[i].v) * ((t - k[i].t) / (k[i + 1].t - k[i].t))
}

// A deep copy with the numbers of time t.
function resolve(v, t) {
    if (isKf(v)) return at(v, t)
    if (Array.isArray(v)) return v.map(function(x) { return resolve(x, t) })
    if (v && typeof v === "object") {
        var o = {}
        for (var k in v) o[k] = resolve(v[k], t)
        return o
    }
    return v
}

function resolveGrade(g, t) {
    if (!g) return g
    var o = JSON.parse(JSON.stringify(g))
    ;(o.nodes || []).forEach(function(n) { if (has(n.params)) n.params = resolve(n.params, t) })
    return o
}

// The same keyframes dt seconds later (a grade pasted onto other media).
function shift(v, dt) {
    if (isKf(v)) return { kf: v.kf.map(function(k) { var c = JSON.parse(JSON.stringify(k)); c.t += dt; return c }) }
    if (Array.isArray(v)) return v.map(function(x) { return shift(x, dt) })
    if (v && typeof v === "object") {
        var o = {}
        for (var k in v) o[k] = shift(v[k], dt)
        return o
    }
    return v
}

// ---- tracks ----
function trackOf(path) {
    return path[0] === "qualifier" ? "qualifier" : path[0] === "windows" ? "window:" + path[1] : path[0] === "key" ? "key" : path[0] === "fx" ? "fx:" + path[1] : "color"
}

function isSwitch(name) { return name === "mix-mono" || name === "mix-lum" }

// fn(holder, name, path) for every number of the track (the holder's member may be replaced)
function eachNumber(params, track, fn) {
    function walk(o, path) {
        for (var k in o) {
            var p = path.concat([Array.isArray(o) ? parseInt(k) : k])
            if (k === "points" || k === "strokes" || k === "track" || k === "objectMask" || isSwitch(k)) continue
            if (p.length > 1 || (k !== "windows" && k !== "qualifier" && k !== "key"))
                if ((typeof o[k] === "number" || isKf(o[k]))) {
                    if (!track || trackOf(p) === track) fn(o, k, p)
                    continue
                }
            if (o[k] && typeof o[k] === "object") walk(o[k], p)
        }
    }
    if (params) walk(params, [])
}

function tracks(node) {
    if (!node) return []
    if (["parallel", "splitter", "combiner"].indexOf(node.type) >= 0) return []
    if (node.type !== "corrector" && node.type !== "between") return [{ id: "color", name: node.type === "layer" ? "Layer Mixer" : node.type === "media" ? "Media" : "LUT" }]
    // Resolve's order: the windows, Color Corrector, Qualifier, Key
    var out = ((node.params || {}).windows || []).map(function(w, i) { return { id: "window:" + i, name: w.name || "Window " + (i + 1) } })
    ;((node.params || {}).fx || []).forEach(function(e, i) {
        if (PE.params(e.type).some(function(p) { return typeof p[2] === "number" })) out.push({ id: "fx:" + i, name: PE.name(e.type) })       // (a Flip has only switches)
    })
    if (node.type === "between") return out.concat([{ id: "qualifier", name: "Qualifier" }])
    out.push({ id: "color", name: "Color Corrector" }, { id: "qualifier", name: "Qualifier" }, { id: "key", name: "Key" })
    return out
}

// Does the node have a number in the track that a keyframe could hold?
function hasNumbers(params, track) {
    var n = 0
    eachNumber(params, track, function() { n++ })
    return n > 0
}

// The track's keyframes: [{t, hold}] in time order (times within eps are one).
function keys(params, track, eps) {
    var all = []
    eachNumber(params, track, function(o, k) { if (isKf(o[k])) all = all.concat(o[k].kf) })
    all.sort(function(a, b) { return a.t - b.t })
    var out = []
    all.forEach(function(k) {
        var l = out.length ? out[out.length - 1] : null
        if (l && k.t - l.t < (eps || 0.001)) l.hold = l.hold || !!k.hold
        else out.push({ t: k.t, hold: !!k.hold })
    })
    return out
}

function keyAt(list, t, eps) {
    for (var i = 0; i < list.length; i++) if (Math.abs(list[i].t - t) < eps) return i
    return -1
}

// v (a {kf}) with the value x at time t
function put(v, t, x, hold, eps) {
    var k = sorted(v), i = keyAt(k, t, eps)
    if (i >= 0) {
        k[i] = { t: k[i].t, v: x }
        if (hold) k[i].hold = true
    } else {
        var n = { t: t, v: x }
        if (hold) n.hold = true
        k.push(n)
        k.sort(function(a, b) { return a.t - b.t })
    }
    return { kf: k }
}

// The number a param of the node has when it is not stored.
function neutral(name) {
    if (/^gain-/.test(name) || ["contrast", "saturation", "opacity", "intensity", "lutIntensity"].indexOf(name) >= 0) return 1
    if (/^mix-(r-r|g-g|b-b|lum)$/.test(name)) return 1
    if (/^mono-/.test(name)) return { r: 0.2126, g: 0.7152, b: 0.0722 }[name.charAt(5)]
    if (name === "lum-mix" || name.indexOf("curve-intensity-") === 0) return 100
    if (/^clip-(low|high)-[rgb]$/.test(name)) return 50
    if (name === "pivot") return 0.435
    if (name === "log-low-range") return 0.333
    if (name === "log-high-range") return 0.55
    return 0
}

// ---- edits ----
// when: {t: media time, eps: half a frame, start: the clip's first frame, auto: function(track) -> bool}
//
// The first frame has a static keyframe by default (Resolve): it is only stored
// once the track gets a keyframe further on - the clip keeps its look up to there.
//
// New values (plain numbers, as the palettes work with them) into the stored
// params. changes: {name: new value}; a number that is unchanged keeps its
// keyframes. A changed one in a track with keyframes:
//   auto on:  gets a dynamic keyframe at t (also the first one of a track)
//   auto off: Resolve's rule: the keyframe at or left of t changes (left of the
//             first: the first)
// and a number that was constant so far keeps its old value at the track's
// other keyframes. Without auto, numbers of a track without keyframes stay constant.
// known: {name: object} the full defaults of qualifier / key.
function write(params, changes, when, known) {
    var out = {}
    for (var p in (params || {})) out[p] = params[p]
    var cache = {}
    function target(track) {
        if (!cache[track]) {
            var ks = keys(params, track, when.eps)
            var i = ks.length - 1
            while (i > 0 && ks[i].t > when.t + when.eps) i--
            var auto = typeof when.auto === "function" ? when.auto(track) : false
            if (auto && !ks.length) ks = firstKeys(when)
            cache[track] = { list: ks, t: auto || i < 0 ? when.t : ks[i].t }
        }
        return cache[track]
    }
    function number(old, x, path, def) {
        var cur = old === undefined ? def : at(old, when.t)
        if (typeof cur !== "number") return x
        if (Math.abs(cur - x) < 1e-9) return old === undefined ? x : old
        var tr = target(trackOf(path))
        if (!tr.list.length) return x
        if (!isKf(old)) old = { kf: tr.list.map(function(k) { return k.hold ? { t: k.t, v: cur, hold: true } : { t: k.t, v: cur } }) }
        var i = keyAt(sorted(old), tr.t, when.eps)
        return put(old, tr.t, x, i >= 0 ? sorted(old)[i].hold : false, when.eps)
    }
    function fold(old, x, path, def) {
        if (path[path.length - 1] === "track") return old === undefined ? x : old      // only WindowTrackTask writes it
        if (["points", "strokes"].indexOf(path[path.length - 1]) >= 0) return x
        if (typeof x === "number" && !isSwitch(path[0])) return number(old, x, path, def)
        if (isKf(x) || !x || typeof x !== "object") return x
        var r = Array.isArray(x) ? [] : {}
        var o = old && typeof old === "object" && !isKf(old) ? old : {}
        var d = def && typeof def === "object" ? def : {}
        for (var k in x) r[k] = fold(o[k], x[k], path.concat([Array.isArray(x) ? parseInt(k) : k]), d[k])
        return r
    }
    for (var c in changes) out[c] = fold(out[c], changes[c], [c], known && known[c] !== undefined ? known[c] : neutral(c))
    return out
}

function edited(params, fn) { var p = JSON.parse(JSON.stringify(params || {})); fn(p); return p }

// What a track without keyframes begins with when one is made at when.t.
function firstKeys(when) {
    return when.t > when.start + when.eps ? [{ t: when.start, hold: true }, { t: when.t, hold: false }] : [{ t: when.t, hold: false }]
}

// A keyframe at t (hold = static): every number of the track gets one with its
// present value. A track without any number starts with a neutral one.
function addKey(params, track, when, hold) {
    return edited(params, function(p) {
        var ks = keys(p, track, when.eps)
        if (!ks.length && !hasNumbers(p, track)) {
            if (track === "color") p["saturation"] = 1
            else if (track === "key") p.key = { outGain: 1 }
            else if (track.indexOf("fx:") === 0) { var e = p.fx[parseInt(track.slice(3))]; e.params = PE.defaults(e.type) }
            else if (track === "qualifier") { p.qualifier = p.qualifier || {}; p.qualifier.finesse = p.qualifier.finesse || {}; p.qualifier.finesse.blackClip = 0 }
        }
        eachNumber(p, track, function(o, k) {
            if (isKf(o[k])) o[k] = put(o[k], when.t, at(o[k], when.t), hold, when.eps)
            else if (!ks.length) {
                var v = o[k]
                o[k] = { kf: firstKeys(when).map(function(e) {
                    var here = Math.abs(e.t - when.t) < when.eps
                    return (here ? hold : e.hold) ? { t: e.t, v: v, hold: true } : { t: e.t, v: v }
                }) }
            }
        })
    })
}

// Without a keyframe left a number keeps the value of the last one removed; a
// lone static one on the first frame is the default one: the number is constant.
function removeKey(params, track, t, eps, start) {
    return edited(params, function(p) {
        eachNumber(p, track, function(o, k) {
            if (!isKf(o[k])) return
            var gone = o[k].kf.filter(function(e) { return Math.abs(e.t - t) < eps })
            if (!gone.length) return
            var left = o[k].kf.filter(function(e) { return Math.abs(e.t - t) >= eps })
            o[k] = !left.length ? gone[0].v : left.length === 1 && left[0].hold && left[0].t < start + eps ? left[0].v : { kf: left }
        })
    })
}

// All keyframes of the track go; the values of time t stay.
function clear(params, track, t) {
    return edited(params, function(p) { eachNumber(p, track, function(o, k) { if (isKf(o[k])) o[k] = at(o[k], t) }) })
}

// The keyframes at `times` go dt seconds further; others already there are replaced.
function moveKeys(params, track, times, dt, eps) {
    if (Math.abs(dt) < 1e-6) return params
    return edited(params, function(p) {
        eachNumber(p, track, function(o, k) {
            if (!isKf(o[k])) return
            var moved = [], rest = []
            o[k].kf.forEach(function(e) { (times.some(function(t) { return Math.abs(e.t - t) < eps }) ? moved : rest).push(e) })
            if (!moved.length) return
            moved.forEach(function(e) { e.t += dt })
            rest = rest.filter(function(e) { return keyAt(moved, e.t, eps) < 0 })
            o[k] = { kf: rest.concat(moved).sort(function(a, b) { return a.t - b.t }) }
        })
    })
}

// Static (hold) <-> dynamic
function setHold(params, track, t, hold, eps) {
    return edited(params, function(p) {
        eachNumber(p, track, function(o, k) { if (isKf(o[k]) && keyAt(o[k].kf, t, eps) >= 0) o[k] = put(o[k], t, at(o[k], t), hold, eps) })
    })
}
