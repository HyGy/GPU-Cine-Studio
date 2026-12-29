.pragma library
// The words of a title that look different from the rest: the title's `spans`,
// [{ from, to, b, i, u, color }] in characters of its text, in order, not
// overlapping. b / i / u: true or false, missing = as the title's font; color:
// "#rrggbb". (src/core/TitleClips.cpp makes the markup of them.)

function chars(spans, length) {
    var out = []
    for (var k = 0; k < length; k++) out.push({})
    ;(spans || []).forEach(function(s) {
        for (var k = Math.max(0, s.from); k < Math.min(length, s.to); k++) {
            out[k] = {}
            ;["b", "i", "u", "color"].forEach(function(p) { if (s[p] !== undefined) out[k][p] = s[p] })
        }
    })
    return out
}
function join(chars) {
    var out = [], last = ""
    chars.forEach(function(c, k) {
        var key = JSON.stringify([c.b, c.i, c.u, c.color])
        if (Object.keys(c).length === 0) { last = ""; return }
        if (key === last) out[out.length - 1].to = k + 1
        else out.push(Object.assign({ from: k, to: k + 1 }, c))
        last = key
    })
    return out
}
// value undefined = as the title's font / colour
function put(spans, length, from, to, prop, value) {
    var c = chars(spans, length)
    for (var k = from; k < Math.min(to, length); k++) { if (value === undefined) delete c[k][prop]; else c[k][prop] = value }
    return join(c)
}
// has every character of the part got it? base = what the title's font does
function all(spans, length, from, to, prop, base) {
    var c = chars(spans, length)
    to = Math.min(to, length)       // (length and selection do not change at once)
    for (var k = from; k < to; k++) if ((c[k][prop] === undefined ? base : c[k][prop]) !== true) return false
    return to > from
}
// The text was edited (one place, the cursor after it): what is typed looks
// like the character before it, or like what it replaces.
function edited(spans, was, now, cursor) {
    var c = chars(spans, was.length), more = now.length - was.length
    var end = 0, most = Math.min(was.length, now.length)
    while (end < Math.min(most, now.length - cursor) && was[was.length - 1 - end] === now[now.length - 1 - end]) end++
    var start = 0
    while (start < most - end && was[start] === now[start]) start++
    var gone = was.length - end - start, like = gone > 0 ? c[start] : start > 0 ? c[start - 1] : {}
    var fresh = []
    for (var k = 0; k < gone + more; k++) fresh.push(Object.assign({}, like))
    return join(c.slice(0, start).concat(fresh, c.slice(start + gone)))
}
