.pragma library
// A title that follows a tracked object (TitleFollow.qml): the movement of the object made even,
// and the few keyframes that say the same.

// One number of the samples ([{t, ...}] in time order) made even: at each a straight line laid through
// its neighbours, the near ones (about `sigma` seconds) counting most. So a movement that goes on
// steadily stays as it is, at both ends too.
function even(samples, key, sigma) {
    var n = samples.length
    if (!(sigma > 0) || n < 3) return samples.map(function(s) { return s[key] })
    return samples.map(function(s, i) {
        var w = 0, wd = 0, wdd = 0, wv = 0, wdv = 0
        function add(o) {
            var d = o.t - s.t
            if (Math.abs(d) > 3 * sigma) return false
            var g = Math.exp(-d * d / (2 * sigma * sigma))
            w += g; wd += g * d; wdd += g * d * d; wv += g * o[key]; wdv += g * d * o[key]
            return true
        }
        for (var a = i; a >= 0 && add(samples[a]); a--) {}
        for (var b = i + 1; b < n && add(samples[b]); b++) {}
        var det = w * wdd - wd * wd
        return det > 1e-9 * w * w * sigma * sigma ? (wdd * wv - wd * wdv) / det : wv / w
    })
}

// keys [{t, v}]: those that a straight line between their neighbours gives within `off` are left out
function thin(keys, off) {
    if (keys.length < 3) return keys
    var keep = new Array(keys.length).fill(false), todo = [[0, keys.length - 1]]
    keep[0] = keep[keys.length - 1] = true
    while (todo.length) {
        var p = todo.pop(), a = keys[p[0]], b = keys[p[1]], worst = off, at = -1
        for (var i = p[0] + 1; i < p[1]; i++) {
            var d = Math.abs(keys[i].v - (a.v + (b.v - a.v) * (keys[i].t - a.t) / (b.t - a.t)))
            if (d > worst) { worst = d; at = i }
        }
        if (at >= 0) { keep[at] = true; todo.push([p[0], at], [at, p[1]]) }
    }
    return keys.filter(function(k, i) { return keep[i] })
}

// a param of an effect at t: a number, or {kf: [{t, v}]} with straight lines
function at(param, t) {
    if (typeof param !== "object" || !param) return Number(param)
    var k = param.kf
    if (t <= k[0].t) return Number(k[0].v)
    for (var i = 1; i < k.length; i++)
        if (t <= k[i].t) return k[i - 1].v + (k[i].v - k[i - 1].v) * (t - k[i - 1].t) / Math.max(1e-9, k[i].t - k[i - 1].t)
    return Number(k[k.length - 1].v)
}
