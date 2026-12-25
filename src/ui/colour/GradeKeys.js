.pragma library
// Keyframes inside a grade node's params (Colour tab). Any number may be
// {kf: [{t, v[, hold]}, ...]}: t = the clip's MEDIA time (s), linear in between,
// hold = the value stays until the next keyframe (Resolve's static keyframe).
// The engine reads the same form (src/core/gl/gstgradegraphcommon.h); the C++
// twin of the maths is src/core/GradeKeys.cpp.
//
// Keyframes are worked with per TRACK, like in Resolve: "color" (the node's own
// numbers), "qualifier", "window:<index>" and "key". A track's keyframe at t is
// the keyframe of every number in it that changes. Switches, modes, curve
// points and window points are constant over the clip.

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
    return path[0] === "qualifier" ? "qualifier" : path[0] === "windows" ? "window:" + path[1] : path[0] === "key" ? "key" : "color"
}

// fn(holder, name, path) for every number of the track (the holder's member may be replaced)
function eachNumber(params, track, fn) {
    function walk(o, path) {
        for (var k in o) {
            var p = path.concat([Array.isArray(o) ? parseInt(k) : k])
            if (k === "points") continue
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
    var out = [{ id: "color", name: node.type === "layer" ? "Layer" : node.type === "lut3d" ? "LUT" : "Color" }]
    if (node.type === "parallel") return []
    var p = node.params || {}
    if (p.qualifier) out.push({ id: "qualifier", name: "Qualifier" })
    ;(p.windows || []).forEach(function(w, i) { out.push({ id: "window:" + i, name: w.name || "Window " + (i + 1) }) })
    if (p.key) out.push({ id: "key", name: "Key" })
    return out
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
    if (name === "lum-mix" || name.indexOf("curve-intensity-") === 0) return 100
    if (/^clip-(low|high)-[rgb]$/.test(name)) return 50
    if (name === "pivot") return 0.435
    if (name === "log-low-range") return 0.333
    if (name === "log-high-range") return 0.55
    return 0
}

// ---- edits ----
// when: {t: media time, eps: half a frame, auto: bool}
//
// New values (plain numbers, as the palettes work with them) into the stored
// params. changes: {name: new value}; a number that is unchanged keeps its
// keyframes. A changed one in a track with keyframes:
//   auto on:  gets a keyframe at t
//   auto off: Resolve's rule: the keyframe at or left of t changes (left of the
//             first: the first)
// and a number that was constant so far keeps its old value at the track's
// other keyframes. In a track without keyframes numbers stay constant.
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
            // a new keyframe inside a held stretch holds too: the steps stay steps
            var held = i >= 0 && ks[i].t <= when.t + when.eps && ks[i].hold
            cache[track] = { list: ks, t: when.auto || i < 0 ? when.t : ks[i].t, hold: held }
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
        return put(old, tr.t, x, i >= 0 ? sorted(old)[i].hold : tr.hold, when.eps)
    }
    function fold(old, x, path, def) {
        if (path[path.length - 1] === "points") return x
        if (typeof x === "number") return number(old, x, path, def)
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

// A keyframe at t: every number of the track gets one with its present value.
// The first keyframe of a track without any number starts with a neutral one.
function addKey(params, track, when) {
    return edited(params, function(p) {
        var ks = keys(p, track, when.eps), n = 0
        var held = false
        ks.forEach(function(k) { if (k.t <= when.t + when.eps) held = k.hold })
        if (!ks.length) {
            eachNumber(p, track, function() { n++ })
            if (!n) {
                if (track === "color") p["saturation"] = 1
                else if (track === "key") p.key = { outGain: 1 }
                else if (track === "qualifier") { p.qualifier = p.qualifier || {}; p.qualifier.finesse = p.qualifier.finesse || {}; p.qualifier.finesse.blackClip = 0 }
            }
        }
        eachNumber(p, track, function(o, k) {
            if (isKf(o[k])) { if (keyAt(o[k].kf, when.t, when.eps) < 0) o[k] = put(o[k], when.t, at(o[k], when.t), held, when.eps) }
            else if (!ks.length) o[k] = { kf: [{ t: when.t, v: o[k] }] }
        })
    })
}

// Without a keyframe left a number keeps the value of the last one removed.
function removeKey(params, track, t, eps) {
    return edited(params, function(p) {
        eachNumber(p, track, function(o, k) {
            if (!isKf(o[k])) return
            var gone = o[k].kf.filter(function(e) { return Math.abs(e.t - t) < eps })
            if (!gone.length) return
            var left = o[k].kf.filter(function(e) { return Math.abs(e.t - t) >= eps })
            o[k] = left.length ? { kf: left } : gone[0].v
        })
    })
}

// All keyframes of the track go; the values of time t stay.
function clear(params, track, t) {
    return edited(params, function(p) { eachNumber(p, track, function(o, k) { if (isKf(o[k])) o[k] = at(o[k], t) }) })
}

// A keyframe already at the new place is replaced.
function moveKey(params, track, from, to, eps) {
    if (Math.abs(from - to) < 1e-6) return params
    return edited(params, function(p) {
        eachNumber(p, track, function(o, k) {
            if (!isKf(o[k])) return
            var i = keyAt(o[k].kf, from, eps)
            if (i < 0) return
            var e = o[k].kf[i]
            var rest = o[k].kf.filter(function(x, j) { return j !== i && Math.abs(x.t - to) >= eps })
            e.t = to
            rest.push(e)
            rest.sort(function(a, b) { return a.t - b.t })
            o[k] = { kf: rest }
        })
    })
}

// Static (hold) <-> dynamic
function setHold(params, track, t, hold, eps) {
    return edited(params, function(p) {
        eachNumber(p, track, function(o, k) { if (isKf(o[k])) o[k] = put(o[k], t, at(o[k], t), hold, eps) })
    })
}
