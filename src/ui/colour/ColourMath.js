.pragma library

// Colour wheel <-> R/G/B parameter mapping (plan_colour_tab.md, M3).
// A wheel point (u, v) in the unit disc is a Cb/Cr direction: u = Cb (right),
// v = Cr (up). Channel deltas (Rec.709 chroma -> RGB):
//   r = 1.5748 v,  g = -0.1873 u - 0.4681 v,  b = 1.8556 u
// times the strength k of the control. lift/gamma/offset store the deltas as
// the per-channel params; gain stores 1 + delta.

var KR = 1.5748
var KG_U = -0.1873
var KG_V = -0.4681
var KB = 1.8556

var strengths = { "lift": 0.25, "gamma": 0.25, "gain": 0.5, "offset": 0.25,
                  "log-shadow": 0.25, "log-midtone": 0.25, "log-highlight": 0.25 }

function neutral(kind) { return kind === "gain" ? 1.0 : 0.0 }

// The numbers under a wheel show what the control does in all (Resolve): the
// master moves all of them. A channel (or Y) stores only its own part.
function shown(kind, own, master) { return kind === "gain" ? own * master : own + master }
function own(kind, value, master) {
    if (kind === "gain") return master < 1e-4 ? 1.0 : Math.max(0, Math.min(16, value / master))
    var lim = kind === "gamma" ? 8 : 2
    return Math.max(-lim, Math.min(lim, value - master))
}

// (u, v) -> [r, g, b] params of the control `kind`.
function wheelToRgb(kind, u, v) {
    var k = strengths[kind]
    var n = neutral(kind)
    return [n + k * KR * v, n + k * (KG_U * u + KG_V * v), n + k * KB * u]
}

// Stored [r, g, b] -> {u, v}: least-squares inverse of wheelToRgb (the three
// channels over-determine the two coordinates; a pure brightness shift of all
// three maps to the centre). Not clamped to the disc.
function rgbToWheel(kind, r, g, b) {
    var k = strengths[kind]
    var n = neutral(kind)
    var d0 = (r - n) / k, d1 = (g - n) / k, d2 = (b - n) / k
    var a11 = KG_U * KG_U + KB * KB
    var a12 = KG_U * KG_V
    var a22 = KR * KR + KG_V * KG_V
    var b1 = KG_U * d1 + KB * d2
    var b2 = KR * d0 + KG_V * d1
    var det = a11 * a22 - a12 * a12
    return { u: (b1 * a22 - a12 * b2) / det, v: (a11 * b2 - a12 * b1) / det }
}

// Colour of the wheel ring at angle a (radians, 0 = right = +Cb): the
// Cb/Cr direction, stretched to a full, vivid colour, as "rgb(r,g,b)".
function ringColor(a, amp) {
    var cb = Math.cos(a) * 0.5 * amp, cr = Math.sin(a) * 0.5 * amp
    var y = 0.55
    var r = y + KR * cr, g = y + KG_U * cb + KG_V * cr, b = y + KB * cb
    var lo = Math.min(r, g, b), hi = Math.max(r, g, b)
    var c = function(x) { return Math.round(255 * (0.08 + 0.92 * (x - lo) / Math.max(1e-6, hi - lo))) }
    return "rgb(" + c(r) + "," + c(g) + "," + c(b) + ")"
}

// Black / white point picker (Resolve's pickers at Lift / Gain): the Lift
// (black) or Gain (white) params that turn the picked INPUT colour rgb (0..1)
// into black / white after the lift and gain steps (gstgradecommon.h steps
// 1-3: y = (L + x wb (1 - L)) G), each channel on its own, so a cast at that
// point goes too. The master takes the part that belongs to the point's
// luma, the channels the rest: with it Lum Mix has nothing to compensate at
// the picked colour. val(name, default) reads the node's current params.
function pickPoint(tool, rgb, val) {
    var lum = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]
    var t = val("temperature", 0), ti = val("tint", 0)
    var wb = [1 + 0.2 * t, 1 - 0.2 * ti, 1 - 0.2 * t]
    var ch = ["r", "g", "b"], p = {}
    var lim = function(v, lo, hi) { return Math.round(Math.max(lo, Math.min(hi, v)) * 1e5) / 1e5 }
    if (tool === "black") {
        var lift = function(x) { x = Math.max(0, Math.min(0.66, x)); return -x / (1 - x) }
        var lm = lift(lum)
        p["lift-master"] = lim(lm, -2, 2)
        if (val("lift-y", 0) !== 0) p["lift-y"] = 0             // it would move the picked point again
        for (var i = 0; i < 3; i++) p["lift-" + ch[i]] = lim(lift(rgb[i] * wb[i]) - lm, -2, 2)
    } else {
        var m = val("lift-master", 0)
        var gain = function(x, L) { return 1 / Math.max(1 / 16, L + x * (1 - L)) }
        var gm = gain(lum, m)
        p["gain-master"] = lim(gm, 0, 16)
        if (val("gain-y", 1) !== 1) p["gain-y"] = 1
        for (var j = 0; j < 3; j++) p["gain-" + ch[j]] = lim(gain(rgb[j] * wb[j], m + val("lift-" + ch[j], 0)) / gm, 0, 16)
    }
    return p
}

// White balance eyedropper: Temp and Tint that make the picked INPUT colour
// neutral in step 1 of gstgradecommon.h (r (1 + 0.2 t) = g (1 - 0.2 tint) = b (1 - 0.2 t)).
function pickWhite(rgb) {
    var r = Math.max(rgb[0], 1 / 255), g = Math.max(rgb[1], 1 / 255), b = Math.max(rgb[2], 1 / 255)
    var lim = function(v) { return Math.round(Math.max(-5, Math.min(5, v)) * 1e4) / 1e4 }
    var t = (b - r) / (0.2 * (b + r))
    return { temperature: lim(t), tint: lim((1 - r * (1 + 0.2 * t) / g) / 0.2) }
}

// Auto balance (the A button): the mean colour of the darkest and of the brightest
// part of the input picture becomes black and white, through Lift and Gain. A cast
// is taken out as far as it is one: a strongly coloured end of the picture (a
// yellow wall) is an object, only its brightness counts.
function autoBalance(levels, val) {
    function calm(c) {
        var l = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]
        var chroma = Math.max(c[0], c[1], c[2]) - Math.min(c[0], c[1], c[2])
        var w = Math.max(0, Math.min(1, (0.4 - chroma) / 0.25))
        return c.map(function(x) { return l + (x - l) * w })
    }
    var p = pickPoint("black", calm(levels.black), val)
    var q = pickPoint("white", calm(levels.white), function(n, d) { return p[n] !== undefined ? p[n] : val(n, d) })
    for (var k in q) p[k] = q[k]
    return p
}
