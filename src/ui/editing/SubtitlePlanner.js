.pragma library
// Subtitle lines from the clips' transcripts. Pure functions; seconds.
// A made line has a key: "<bin item>@<ms in the file>.<part>#<nth on the timeline>",
// so the same words are found again after the clips were moved or cut.

var MAX_CHARS = 84      // two lines of 42

// Long sentences in parts of at most MAX_CHARS, the time shared by length.
function parts(line, max) {
    max = max || MAX_CHARS
    var text = line.text.replace(/\s+/g, " ").trim(), out = []
    if (text === "") return out
    var n = Math.ceil(text.length / max), rest = text, texts = []
    while (n > 1 && rest.length > max) {
        var aim = rest.length / n, best = -1, score = 1e9
        for (var i = 1; i < rest.length && i <= max; i++) {
            if (rest[i] !== " ") continue
            var sc = Math.abs(i - aim) - (/[.!?…]/.test(rest[i - 1]) ? aim * 0.4 : /[,;:–-]/.test(rest[i - 1]) ? aim * 0.25 : 0)
            if (sc < score) { score = sc; best = i }
        }
        if (best < 0) best = max            // one endless word
        texts.push(rest.slice(0, best).trim())
        rest = rest.slice(best).trim()
        n = Math.max(1, n - 1)
        if (n === 1 && rest.length > max) n = Math.ceil(rest.length / max)
    }
    if (rest !== "") texts.push(rest)
    var total = texts.reduce(function(a, t) { return a + t.length }, 0), at = line.s
    texts.forEach(function(t, i) {
        var d = (line.e - line.s) * t.length / total
        out.push({ s: at, e: at + d, text: t, part: i, start: line.s })
        at += d
    })
    return out
}

// clips: [{ from, to, off, itemId, path, track }] that are heard; linesOf(path) -> [{ s, e, text }]
function make(clips, linesOf, fps) {
    var out = [], cache = new Map(), last = new Map()
    clips.slice().sort(function(a, b) { return a.from - b.from || a.track - b.track }).forEach(function(c) {
        if (!cache.has(c.path)) {
            var all = []
            ;(linesOf(c.path) || []).forEach(function(l) { all = all.concat(parts(l)) })
            cache.set(c.path, all)
        }
        var sp = c.speed || 1, end = c.off + (c.to - c.from) * sp
        cache.get(c.path).forEach(function(l) {
            var a = Math.max(l.s, c.off), b = Math.min(l.e, end)
            if (b - a < 1e-6) return
            var base = c.itemId + "@" + Math.round(l.start * 1000) + "." + l.part, was = last.get(base)
            var s = c.from + (a - c.off) / sp, e = c.from + (b - c.off) / sp
            // cut in two without a gap: still one line
            if (was && Math.abs(was.e - s) < 0.5 / fps && Math.abs(was.fileEnd - a) < 0.5 / fps) { was.e = e; was.fileEnd = b; was.heard += b - a; return }
            var line = { s: s, e: e, text: l.text, base: base, fileEnd: b, heard: b - a, whole: l.e - l.s }
            last.set(base, line)
            out.push(line)
        })
    })
    var nth = new Map()
    // half of it must be heard: nobody knows which words the cut has left
    return out.filter(function(l) { return l.heard >= l.whole * 0.5 }).sort(function(a, b) { return a.s - b.s }).map(function(l) {
        var n = nth.get(l.base) || 0
        nth.set(l.base, n + 1)
        return { s: frame(l.s, fps), e: frame(l.e, fps), text: l.text, key: l.base + "#" + n }
    })
}
function frame(t, fps) { return Math.round(t * fps) / fps }

// The track's lines after an update: what the user did to a line stays (its
// words, how much it was moved, that it was deleted); own lines stay where they
// are. -> { lines (without ids for new ones), lost: corrected lines whose words are not there any more }
function update(made, lines, gone, fps) {
    var byKey = new Map(), used = new Set(), out = []
    lines.forEach(function(l) { if (l.key) { if (!byKey.has(l.key)) byKey.set(l.key, []); byKey.get(l.key).push(l) } else out.push(l) })
    var dead = new Set(gone || [])
    made.forEach(function(m) {
        used.add(m.key)
        var olds = byKey.get(m.key)
        if (!olds) { if (!dead.has(m.key)) out.push({ s: m.s, e: m.e, text: m.text, key: m.key }); return }
        olds.forEach(function(o) {
            out.push(Object.assign({}, o, { s: Math.max(0, m.s + (o.ds || 0)), e: m.e + (o.de || 0), text: o.edited ? o.text : m.text }))
        })
    })
    var lost = lines.filter(function(l) { return l.key && l.edited && !used.has(l.key) }).length
    return { lines: tidy(out, fps), lost: lost }
}

// In order and never over each other: the earlier one ends where the next
// begins; two that begin together become one.
function tidy(lines, fps) {
    var l = lines.filter(function(x) { return x.e - x.s > 0.5 / fps }).sort(function(a, b) { return a.s - b.s }), out = []
    l.forEach(function(x) {
        var p = out[out.length - 1]
        if (p && p.e > x.s + 1e-6) {
            if (x.s - p.s < 2.5 / fps) {
                out[out.length - 1] = Object.assign({}, p, { e: Math.max(p.e, x.e), text: p.text === x.text ? p.text : p.text + "\n" + x.text })
                return
            }
            out[out.length - 1] = Object.assign({}, p, { e: x.s })
        }
        out.push(x)
    })
    return out
}

// The line at a time; lines are in order.
function at(lines, t) {
    var lo = 0
    for (var hi = lines.length; lo < hi;) { var mid = (lo + hi) >> 1; if (lines[mid].s <= t) lo = mid + 1; else hi = mid }
    return lo > 0 && t < lines[lo - 1].e ? lines[lo - 1] : null
}
