.pragma library
.import "GradeKeys.js" as GK
// The track of a window (Colour tab, Tracker palette): window.track = {x, y, s, r},
// each a number or keyframes over the clip's media time. It comes ON TOP of the
// window's own values, so a tracked window can still be moved, sized and keyframed:
//   pan + x, tilt + y (% of the picture), size * s, rotate + r (degrees).
// The engine does the same (gstgradegraphcommon.h, gg_matte_parse), and
// ColourMatte.cpp for the Highlight.

function has(w) { return !!w && !!w.track }

// The window where it is at this moment (its values resolved, GradeKeys.resolve).
function shown(w) {
    if (!has(w)) return w
    var o = {}
    for (var k in w) o[k] = w[k]
    o.pan = w.pan + (w.track.x || 0)
    o.tilt = w.tilt + (w.track.y || 0)
    o.size = w.size * (w.track.s === undefined ? 1 : w.track.s)
    o.rotate = w.rotate + (w.track.r || 0)
    return o
}

// Its outline around its centre, in picture heights, y down. A gradient has none:
// the whole picture is followed.
function outline(w) {
    if (w.type === "gradient") return []
    var a = Math.pow(2, (w.aspect - 50) / 25), hs = 0.25 * w.size / 50, hw = hs * a, hh = hs / a
    var t = -w.rotate * Math.PI / 180, c = Math.cos(t), s = Math.sin(t), p = []
    if (w.type === "circle") for (var i = 0; i < 32; i++) p.push([Math.cos(i * Math.PI / 16) * hw, Math.sin(i * Math.PI / 16) * hh])
    else if (w.points) p = w.points.map(function(q) { return [q[0] * 2 * hw, q[1] * 2 * hh] })
    else p = [[-hw, -hh], [hw, -hh], [hw, hh], [-hw, hh]]
    return p.map(function(q) { return [q[0] * c - q[1] * s, q[0] * s + q[1] * c] })
}

var NAMES = ["x", "y", "s", "r"]
var NEUTRAL = { x: 0, y: 0, s: 1, r: 0 }
var FINE = { x: 0.02, y: 0.02, s: 0.0005, r: 0.03 }        // how far a line may be from the samples

function range(track) {
    if (!track || !GK.isKf(track.x) || !track.x.kf.length) return null
    return [track.x.kf[0].t, track.x.kf[track.x.kf.length - 1].t]
}

// Only the keyframes the straight lines between them need (Douglas-Peucker).
function thin(k, eps) {
    if (k.length < 3) return k
    var keep = new Map([[0, true], [k.length - 1, true]]), todo = [[0, k.length - 1]]
    while (todo.length) {
        var r = todo.pop(), a = k[r[0]], b = k[r[1]], worst = eps, at = -1
        for (var i = r[0] + 1; i < r[1]; i++) {
            var d = Math.abs(k[i].v - (a.v + (b.v - a.v) * (k[i].t - a.t) / (b.t - a.t)))
            if (d > worst) { worst = d; at = i }
        }
        if (at >= 0) { keep.set(at, true); todo.push([r[0], at], [at, r[1]]) }
    }
    return k.filter(function(x, i) { return keep.has(i) })
}

// New samples ({t, x, y, s, r} against the window as it was shown at `at`) into the
// track there was: they replace the part of the time they cover.
function merge(old, samples, at) {
    var out = {}, a = samples[0].t, b = samples[samples.length - 1].t
    NAMES.forEach(function(n) {
        var was = old && old[n] !== undefined ? old[n] : NEUTRAL[n], base = GK.at(was, at)
        var k = samples.map(function(p) { return { t: Math.round(p.t * 1e5) / 1e5, v: n === "s" ? base * p.s : base + p[n] } })
        k = thin(k, FINE[n]).map(function(p) { return { t: p.t, v: Math.round(p.v * 1e5) / 1e5 } })
        var rest = GK.isKf(was) ? was.kf : []
        out[n] = { kf: rest.filter(function(p) { return p.t < a - 0.0005 }).concat(k, rest.filter(function(p) { return p.t > b + 0.0005 })) }
    })
    return out
}
