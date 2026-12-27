// Cases of tst_pushplanner.cpp. Each returns "" or what was wrong.

function clip(id, track, start, dur, extra) {
    var c = { clipId: id, trackId: track, startTime: start, durationSeconds: dur,
              isLinked: false, linkedClipId: "", hasTransition: false, transitionOriginalBId: "" }
    for (var k in (extra || {})) c[k] = extra[k]
    return c
}
function linked(a, b) { a.isLinked = b.isLinked = true; a.linkedClipId = b.clipId; b.linkedClipId = a.clipId; return [a, b] }
function trans(a, b) { a.hasTransition = true; a.transitionOriginalBId = b.clipId; return [a, b] }
function piece(track, start, dur) { return { trackId: track, start: start, end: start + dur } }
function shiftsText(r) {
    var out = []
    r.shifts.forEach(function(v, k) { if (v) out.push(k + "+" + Math.round(v * 1000) / 1000) })
    return out.sort().join(" ")
}
// want: true/false = ok; shifts: "a+2 b+2"; reason: part of the refusal
function expect(r, ok, shifts, reason) {
    if (r.ok !== ok) return "ok=" + r.ok + " (" + r.reason + ") " + shiftsText(r)
    if (ok && shiftsText(r) !== (shifts || "")) return "shifts '" + shiftsText(r) + "', expected '" + (shifts || "") + "'"
    if (!ok && reason && r.reason.indexOf(reason) < 0) return "reason: " + r.reason
    return ""
}
function all(list) { return list.filter(function(x) { return x !== "" }).join("; ") }
var MODES = ["off", "all", "next"]

// a clip that is a timeline: `nested` = the inner length it was made for
function tl(id, track, start, dur, nested, extra) {
    return clip(id, track, start, dur, Object.assign({ clipKind: "timeline", timelineRef: "in", nestedLength: nested, sourceOffset: 0 }, extra || {}))
}
// "id start dur, ..." of what changed, then "!id" of the refused ones
function follow(clips, len, locked, mode) {
    var before = JSON.stringify(clips), out = []
    var r = followLengths(clips, function() { return len }, locked, mode, 25)
    if (JSON.stringify(clips) !== before) return "the input was changed"
    r.changes.forEach(function(v, k) { out.push(k + " " + Math.round(v.start * 1000) / 1000 + " " + Math.round(v.duration * 1000) / 1000) })
    r.refused.forEach(function(x) { out.push("!" + x.clipId) })
    return out.sort().join(", ")
}
function same(got, want) { return got === want ? "" : "got '" + got + "', expected '" + want + "'" }

function slid(clips, pairs, delta, ripple, locked) {
    var r = slide(clips, pairs, delta, ripple, locked || []), out = []
    if (!r.ok) return "!" + r.reason
    r.shifts.forEach(function(v, k) { out.push(k + (v > 0 ? "+" : "") + v) })
    return out.sort().join(" ")
}

var cases = {
    "speed: shorter and longer, with and without ripple": function() {
        function run(clips, d, mode, locked) {
            var r = changeLengths(clips, new Map(d), mode, locked || [], 25), out = []
            if (!r.ok) return "!" + r.reason
            r.changes.forEach(function(v, k) { out.push(k + " " + Math.round(v.start * 1000) / 1000 + " " + Math.round(v.duration * 1000) / 1000) })
            return out.sort().join(", ")
        }
        var list = function() { return linked(clip("a", "V1", 0, 4), clip("as", "A1", 0, 4)).concat([clip("b", "V1", 4, 2), clip("c", "V2", 5, 2)]) }
        var both = function(x) { return [["a", x], ["as", x]] }
        return all([same(run(list(), both(-2), "off"), "a 0 2, as 0 2"),
                    same(run(list(), both(-2), "track"), "a 0 2, as 0 2, b 2 2"),
                    same(run(list(), both(-2), "all"), "a 0 2, as 0 2, b 2 2, c 3 2"),
                    same(run(list(), both(4), "track"), "a 0 8, as 0 8, b 8 2"),
                    same(run(list(), both(4), "off").charAt(0), "!"),
                    same(run([clip("a", "V1", 0, 4), clip("b", "V1", 9, 2)], [["a", 4]], "off"), "a 0 8"),
                    same(run(trans(clip("a", "V1", 0, 4), clip("b", "V1", 3, 3)), [["a", -2]], "track"), "a 0 2, b 1 3"),
                    same(run(trans(clip("a", "V1", 0, 4), clip("b", "V1", 3, 3)), [["a", -3.2]], "track").charAt(0), "!"),
                    same(run([clip("a", "V1", 0, 4), clip("b", "V1", 4, 4), clip("c", "V1", 8, 1)], [["a", -2], ["b", -2]], "track"), "a 0 2, b 2 2, c 4 1")])
    },
    "slide: ripple decides about what is behind": function() {
        var c = [clip("a", "V1", 0, 5), clip("b", "V1", 5, 5), clip("c", "V1", 10, 5)]
                .concat(linked(clip("d", "V1", 16, 5), clip("e", "A1", 16, 5))).concat([clip("f", "V2", 7, 1)])
        var p = [{ a: "a", b: "b" }]
        return all([same(slid(c, p, -2, "off"), "b-2"), same(slid(c, p, -2, "track"), "b-2 c-2 d-2 e-2"),
                    same(slid(c, p, -2, "all"), "b-2 c-2 d-2 e-2 f-2")])
    },
    "slide: back again": function() {
        var c = [clip("a", "V1", 0, 5), clip("b", "V1", 3, 5), clip("c", "V1", 8, 5)]
        trans(c[0], c[1])
        var p = [{ a: "a", b: "b" }]
        return all([same(slid(c, p, 2, "track"), "b+2 c+2"), same(slid(c, p, 2, "off"), "!there is no room behind the right clip"),
                    same(slid([c[0], c[1]], p, 2, "off"), "b+2")])
    },
    "slide: picture and sound, a chain behind": function() {
        var av = linked(clip("a", "V1", 0, 5), clip("a2", "A1", 0, 5)), bv = linked(clip("b", "V1", 5, 5), clip("b2", "A1", 5, 5))
        var c = clip("c", "V1", 9, 5)
        trans(bv[0], c)
        return same(slid(av.concat(bv, [c]), [{ a: "a", b: "b" }, { a: "a2", b: "b2" }], -2, "off"), "b-2 b2-2 c-2")
    },
    "slide: its sound would run into another clip": function() {
        var bv = linked(clip("b", "V1", 5, 5), clip("b2", "A1", 5, 5))
        return same(slid([clip("a", "V1", 0, 5), clip("m", "A1", 0, 5)].concat(bv), [{ a: "a", b: "b" }], -2, "track"),
                    "!a clip on another track is in the way")
    },
    "slide: locked tracks stay": function() {
        var bv = linked(clip("b", "V1", 5, 5), clip("b2", "A1", 5, 5))
        var c = [clip("a", "V1", 0, 5), clip("x", "V1", 5, 5)].concat(linked(clip("l", "V1", 12, 2), clip("l2", "A1", 12, 2)), [clip("z", "V1", 15, 2)])
        return all([same(slid([c[0]].concat(bv), [{ a: "a", b: "b" }], -2, "off", ["A1"]), "!the right clip is tied to a locked track"),
                    same(slid(c, [{ a: "a", b: "x" }], -2, "track", ["A1"]), "x-2")])
    },
    "inner longer: everything behind moves": function() {
        var c = linked(tl("n", "V1", 2, 10, 10), tl("m", "A1", 2, 10, 10))
                .concat([clip("a", "V1", 0, 2), clip("b", "V1", 12, 3), clip("c", "V2", 20, 3), clip("over", "V2", 5, 9)])
        var want = "b 14 3, c 22 3, m 2 12, n 2 12"
        return all([same(follow(c, 12, [], "off"), want), same(follow(c, 12, [], "all"), want),
                    same(follow(c, 12, [], "next"), "b 14 3, m 2 12, n 2 12")])
    },
    "inner longer: next clip only moves when it must": function() {
        var c = [tl("n", "V1", 0, 10, 10), clip("b", "V1", 11, 3), clip("c", "V1", 20, 3)]
        return all([same(follow(c, 12, [], "next"), "b 12 3, n 0 12"), same(follow(c, 10.5, [], "next"), "n 0 10.5")])
    },
    "inner shorter: back again": function() {
        var c = [tl("n", "V1", 0, 12, 12), clip("b", "V1", 12, 3), clip("c", "A1", 14, 3)]
        return all([same(follow(c, 10, [], "off"), "b 10 3, c 12 3, n 0 10"), same(follow(c, 10, [], "next"), "n 0 10")])
    },
    "inner shorter, no way back: the gap stays": function() {
        var c = [tl("n", "V1", 0, 12, 12), clip("b", "V1", 12, 3), clip("x", "V2", 5, 9), clip("y", "V2", 14, 3)]
        return same(follow(c, 10, [], "off"), "n 0 10")
    },
    "a cut end stays, a start offset counts": function() {
        return all([same(follow([tl("n", "V1", 0, 6, 10)], 12, [], "off"), ""), same(follow([tl("n", "V1", 0, 6, 10)], 8, [], "off"), ""),
                    same(follow([tl("n", "V1", 0, 6, 10)], 4, [], "off"), "n 0 4"),
                    same(follow([tl("n", "V1", 0, 7, 10, { sourceOffset: 3 })], 12, [], "off"), "n 0 9"),
                    same(follow([tl("n", "V1", 0, 7, 10, { sourceOffset: 3 })], 2, [], "off"), ""),
                    same(follow([tl("n", "V1", 0, 10, 10)], -1, [], "off"), "")])
    },
    "a cut end comes back when the inner one is long enough again": function() {
        // [inner lengths one after the other] -> "duration/kept cut" after each
        function run(c, lens) {
            var list = [c, clip("b", "V1", c.startTime + c.durationSeconds, 1)], out = []
            lens.forEach(function(len) {
                var r = followLengths(list, function() { return len }, [], "off", 25)
                list = list.map(function(x) {
                    var ch = r.changes.get(x.clipId), o = Object.assign({}, x)
                    if (r.lengths.has(x.clipId)) o.nestedLength = r.lengths.get(x.clipId)
                    if (r.cuts.has(x.clipId)) o.nestedCut = r.cuts.get(x.clipId)
                    if (ch) { o.startTime = ch.start; o.durationSeconds = ch.duration; if (x.clipKind) o.nestedCut = ch.cut }
                    return o
                })
                out.push(list[0].durationSeconds + "/" + (list[0].nestedCut || 0) + "/" + list[1].startTime)
            })
            return out.join(" ")
        }
        return all([same(run(tl("n", "V1", 0, 6, 10), [4, 10]), "4/6/4 6/0/6"),
                    same(run(tl("n", "V1", 0, 6, 10), [6, 10, 12]), "6/6/6 6/6/6 6/6/6"),
                    same(run(tl("n", "V1", 0, 6, 10), [4, 3, 5, 6, 10]), "4/6/4 3/6/3 5/6/5 6/6/6 6/6/6"),
                    same(run(tl("n", "V1", 0, 10, 10), [4, 12]), "4/0/4 12/0/12"),
                    same(run(tl("n", "V1", 0, 4, 10, { sourceOffset: 3 }), [5, 10]), "2/7/2 4/0/4")])
    },
    "its transition goes along": function() {
        var c = trans(tl("n", "V1", 0, 10, 10), clip("b", "V1", 9, 4)).concat([clip("d", "V1", 13, 2)])
        return all([same(follow(c, 12, [], "off"), "b 11 4, d 15 2, n 0 12"), same(follow(c, 8, [], "off"), "b 7 4, d 11 2, n 0 8"),
                    same(follow(c, 12, [], "next"), "!n")])
    },
    "too short for its transitions": function() {
        var a = clip("a", "V1", 0, 3), n = tl("n", "V1", 2, 5, 5), b = clip("b", "V1", 6, 4)
        trans(a, n); trans(n, b)
        return same(follow([a, n, b], 1.5, [], "off"), "!n")
    },
    "locked tracks": function() {
        var c = [tl("n", "V1", 0, 10, 10), clip("b", "V1", 10, 3), clip("l", "V2", 10, 3)]
        return all([same(follow(c, 12, ["V1"], "off"), "!n"), same(follow(c, 12, ["V2"], "off"), "b 12 3, n 0 12"),
                    same(follow([tl("n", "V1", 0, 10, 10)].concat(linked(clip("b", "V1", 10, 3), clip("l", "A1", 10, 3))), 12, ["A1"], "off"), "!n")])
    },
    "the same timeline twice": function() {
        return all([same(follow([tl("n", "V1", 0, 10, 10), tl("m", "V1", 10, 10, 10), clip("b", "V1", 20, 1)], 12, [], "off"),
                         "b 24 1, m 12 12, n 0 12"),
                    same(follow([tl("n", "V1", 0, 10, 10), tl("m", "V2", 0, 10, 10), clip("b", "V1", 10, 1)], 12, [], "off"),
                         "b 12 1, m 0 12, n 0 12")])
    },
    "fits": function() {
        var c = [clip("a", "V1", 0, 2), clip("b", "V1", 6, 2)]
        return all(MODES.map(function(m) { return expect(plan([piece("V1", 3, 2)], c, [], m, 25), true) }))
    },
    "exact touch": function() {
        var c = [clip("a", "V1", 0, 2), clip("b", "V1", 4, 2)]
        return all(MODES.map(function(m) { return expect(plan([piece("V1", 2, 2)], c, [], m, 25), true) }))
    },
    "meets an edge within half a frame": function() {
        var c = [clip("a", "V1", 0, 2.001)]
        var r = plan([piece("V1", 2, 2)], c, [], "off", 25)
        return all([expect(r, true), Math.abs(r.offset - 0.001) < 1e-9 ? "" : "offset " + r.offset])
    },
    "inside a clip": function() {
        var c = [clip("a", "V1", 0, 4)]
        return all(MODES.map(function(m) { return expect(plan([piece("V1", 2, 1)], c, [], m, 25), false, "", "split") }))
    },
    "inside a transition": function() {
        var c = trans(clip("a", "V1", 0, 3), clip("b", "V1", 2, 3))
        return all(MODES.map(function(m) { return expect(plan([piece("V1", 2.5, 1)], c, [], m, 25), false, "", "split") }))
    },
    "T inside a clip on the other track": function() {
        var c = [clip("a", "V1", 0, 4), clip("b", "A1", 5, 1)]
        return expect(plan([piece("A1", 1, 5), piece("V1", 4, 2)], c, [], "all", 25), false, "", "split")
    },
    "off refuses": function() {
        return expect(plan([piece("V1", 0, 3)], [clip("a", "V1", 2, 2)], [], "off", 25), false, "", "turn on Push")
    },
    "transition chain moves whole": function() {
        var a = clip("a", "V1", 2, 3), b = clip("b", "V1", 4, 3), c = clip("c", "V1", 6, 2)
        trans(a, b); trans(b, c)
        return all(["all", "next"].map(function(m) {
            return expect(plan([piece("V1", 0, 4)], [a, b, c], [], m, 25), true, "a+2 b+2 c+2") }))
    },
    "J-cut pair across T stays": function() {
        var p = linked(clip("v", "V1", 3, 2), clip("x", "A1", 1, 4))
        return expect(plan([piece("V1", 2, 2)], p, [], "all", 25), false, "", "does not move")
    },
    "music bed stays and gaps preserved": function() {
        var c = [clip("music", "A1", 0, 20), clip("a", "V1", 2, 2), clip("b", "V1", 5, 1), clip("t", "V2", 3, 1)]
        return expect(plan([piece("V1", 1, 2)], c, [], "all", 25), true, "a+1 b+1 t+1")
    },
    "next clip with enough space": function() {
        var p = linked(clip("a", "V1", 2, 2), clip("x", "A1", 2, 2))
        var c = p.concat([clip("b", "V1", 8, 2), clip("y", "A1", 6, 1), clip("t", "V2", 2, 2)])
        return expect(plan([piece("V1", 0, 3), piece("A1", 0, 3)], c, [], "next", 25), true, "a+1 x+1")
    },
    "next clip with too little space": function() {
        var c = [clip("a", "V1", 2, 2), clip("b", "V1", 4.5, 1)]
        return expect(plan([piece("V1", 0, 3)], c, [], "next", 25), false, "", "cannot move far enough")
    },
    "next clip: the partner has no space": function() {
        var c = linked(clip("a", "V1", 2, 2), clip("x", "A1", 2, 2)).concat([clip("y", "A1", 4, 1)])
        return expect(plan([piece("V1", 0, 3)], c, [], "next", 25), false, "", "cannot move far enough")
    },
    "locked track stays": function() {
        var c = [clip("a", "V1", 2, 2), clip("l", "V2", 2, 2)]
        return expect(plan([piece("V1", 0, 3)], c, ["V2"], "all", 25), true, "a+1")
    },
    "unit with a locked half never moves": function() {
        var c = linked(clip("a", "V1", 2, 2), clip("x", "A1", 2, 2))
        return all(["all", "next"].map(function(m) { return expect(plan([piece("V1", 0, 3)], c, ["A1"], m, 25), false) }))
    },
    "piece on a locked track": function() {
        return expect(plan([piece("V1", 0, 3)], [], ["V1"], "all", 25), false, "", "locked")
    },
    "two pieces on two tracks": function() {
        var c = [clip("a", "V1", 4, 2), clip("x", "A1", 3, 2)]
        return all([expect(plan([piece("V1", 0, 5), piece("A1", 0, 5)], c, [], "all", 25), true, "a+2 x+2"),
                    expect(plan([piece("V1", 0, 5), piece("A1", 0, 5)], c, [], "next", 25), true, "a+1 x+2")])
    },
    "whole frames at 25": function() {
        var r = plan([piece("V1", 0, 3.01)], [clip("a", "V1", 2, 2)], [], "all", 25)
        return all([expect(r, true, "a+1.04")])
    },
    "whole frames at 29.97": function() {
        var fps = 30000 / 1001
        var r = plan([piece("V1", 0, 3)], [clip("a", "V1", 2, 2)], [], "all", fps)
        var frames = r.shifts.get("a") * fps
        return r.ok && Math.abs(frames - Math.round(frames)) < 1e-6 && Math.round(frames) === 30 ? "" : "frames " + frames
    }
}

// Random timelines: never a new overlap, never a changed clip, linked pairs and
// transitions keep their distance.
function randomTimelines(count) {
    var seed = 12345
    function rnd() { seed = (seed * 48271) % 2147483647; return seed / 2147483647 }
    var tracks = ["V2", "V1", "A1", "A2"]
    var fpsList = [25, 30000 / 1001]
    var moved = 0, refusedCount = 0
    for (var n = 0; n < count; n++) {
        var fps = fpsList[n % 2], frame = 1 / fps
        var clips = [], end = { V2: 0, V1: 0, A1: 0, A2: 0 }, id = 0
        for (var i = 0; i < 14; i++) {
            var t = tracks[Math.floor(rnd() * 4)]
            var start = end[t] + Math.floor(rnd() * 80) * frame, dur = (10 + Math.floor(rnd() * 90)) * frame
            var a = clip("c" + (id++), t, start, dur)
            clips.push(a)
            end[t] = start + dur
            var roll = rnd()
            if (roll < 0.25 && t.charAt(0) === "V") {
                var other = "A" + t.charAt(1)
                var s2 = Math.max(end[other], start + Math.floor(rnd() * 10 - 5) * frame)
                var x = clip("c" + (id++), other, s2, dur)
                clips.push(x)
                linked(a, x)
                end[other] = s2 + dur
            } else if (roll < 0.4) {
                var b = clip("c" + (id++), t, start + dur - 5 * frame, (20 + Math.floor(rnd() * 40)) * frame)
                clips.push(b)
                trans(a, b)
                end[t] = b.startTime + b.durationSeconds
            }
        }
        var locked = rnd() < 0.3 ? [tracks[Math.floor(rnd() * 4)]] : []
        var at = Math.floor(rnd() * 300) * frame
        var len = (1 + Math.floor(rnd() * 120)) * frame
        var pieces = [piece("V1", at, len)]
        if (rnd() < 0.5) pieces.push(piece("A1", at + Math.floor(rnd() * 20) * frame, len))
        var mode = MODES[1 + (n >> 1) % 2]
        var before = JSON.stringify(clips)
        var r = plan(pieces, clips, locked, mode, fps)
        if (JSON.stringify(clips) !== before) return "#" + n + " the input was changed"
        if (!r.ok) { refusedCount++; continue }
        var after = clips.map(function(c) {
            var d = r.shifts.get(c.clipId) || 0
            return clip(c.clipId, c.trackId, c.startTime + d, c.durationSeconds)
        })
        var where = {}
        after.forEach(function(c, k) { where[c.clipId] = k })
        for (var p = 0; p < clips.length; p++) {
            var c0 = clips[p], c1 = after[p], d = c1.startTime - c0.startTime
            if (d < -1e-9) return "#" + n + " a clip moved left"
            if (d > 1e-9) moved++
            if (d > 1e-9 && locked.indexOf(c0.trackId) >= 0) return "#" + n + " a locked clip moved"
            var tied = [c0.isLinked ? c0.linkedClipId : "", c0.hasTransition ? c0.transitionOriginalBId : ""]
            for (var q = 0; q < tied.length; q++) {
                if (tied[q] === "") continue
                var o = where[tied[q]]
                if (Math.abs((after[o].startTime - clips[o].startTime) - d) > 1e-9) return "#" + n + " a pair came apart"
            }
            for (var m = p + 1; m < clips.length; m++) {
                if (clips[m].trackId !== c0.trackId) continue
                var was = Math.max(0, Math.min(c0.startTime + c0.durationSeconds, clips[m].startTime + clips[m].durationSeconds)
                                      - Math.max(c0.startTime, clips[m].startTime))
                var is = Math.min(c1.startTime + c1.durationSeconds, after[m].startTime + after[m].durationSeconds)
                         - Math.max(c1.startTime, after[m].startTime)
                if (is > was + 1e-5) return "#" + n + " new overlap on " + c0.trackId
            }
            for (var s = 0; s < pieces.length; s++) {
                if (pieces[s].trackId !== c0.trackId) continue
                var over = Math.min(c1.startTime + c1.durationSeconds, pieces[s].end + r.offset)
                           - Math.max(c1.startTime, pieces[s].start + r.offset)
                if (over > 1e-5) return "#" + n + " a piece overlaps " + c0.clipId
            }
        }
    }
    // the draw must really exercise both outcomes
    return moved > 100 && refusedCount > 20 ? "" : "weak draw: moved " + moved + " refused " + refusedCount
}
