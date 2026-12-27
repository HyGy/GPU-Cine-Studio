.pragma library

// Where do new pieces fit on the timeline, and what has to move for them?
// Used by Paste and by the Project Bin drop. Pure: nothing is written.
//
// plan(pieces, clips, lockedTracks, mode, fps)
//   pieces:       [{trackId, start, end}] - what is to be placed (seconds)
//   clips:        the timeline's clip records (clipId, trackId, startTime,
//                 durationSeconds, isLinked, linkedClipId, hasTransition,
//                 transitionOriginalBId)
//   lockedTracks: [trackId]
//   mode:         "off" | "all" (whole timeline) | "next" (next clip only)
// -> {ok, reason, offset, shift, shifts: Map clipId -> seconds}
//   offset: to be added to every piece start (under half a frame: a piece that
//           meets a clip edge to within rounding is put exactly on it)
//   shift:  the largest of the shifts
//
// Nothing is ever cut, shortened or overwritten: a unit (clips connected by
// links and transitions) moves as a whole or not at all.

var EPS = 1e-6

function overlapLength(s1, e1, s2, e2) { return Math.min(e1, e2) - Math.max(s1, s2) }
function endOf(c) { return c.startTime + c.durationSeconds }

function result(ok, reason, offset, shifts) {
    var max = 0
    shifts.forEach(function(v) { if (v > max) max = v })
    return { ok: ok, reason: reason, offset: offset, shift: max, shifts: shifts }
}
function refused(reason) { return result(false, reason, 0, new Map()) }

// clipId -> unit; a unit = {clips: [], locked: bool}
function buildUnits(clips, locked) {
    var parent = new Map()
    function find(id) {
        while (parent.get(id) !== id) {
            parent.set(id, parent.get(parent.get(id)))
            id = parent.get(id)
        }
        return id
    }
    function join(a, b) { if (parent.has(b)) parent.set(find(a), find(b)) }
    var i, c
    for (i = 0; i < clips.length; i++) parent.set(clips[i].clipId, clips[i].clipId)
    for (i = 0; i < clips.length; i++) {
        c = clips[i]
        if (c.isLinked && c.linkedClipId) join(c.clipId, c.linkedClipId)
        if (c.hasTransition && c.transitionOriginalBId) join(c.clipId, c.transitionOriginalBId)
    }
    var roots = new Map()
    var units = new Map()
    for (i = 0; i < clips.length; i++) {
        c = clips[i]
        var r = find(c.clipId)
        if (!roots.has(r)) roots.set(r, { clips: [], locked: false })
        var u = roots.get(r)
        u.clips.push(c)
        if (locked.has(c.trackId)) u.locked = true
        units.set(c.clipId, u)
    }
    return units
}

// The correction that puts a piece exactly on a clip edge it meets to within
// half a frame.
function snapOffset(pieces, clips, tol) {
    var later = 0, earlier = 0
    for (var i = 0; i < pieces.length; i++) {
        var p = pieces[i]
        for (var j = 0; j < clips.length; j++) {
            var c = clips[j]
            if (c.trackId !== p.trackId) continue
            var head = endOf(c) - p.start          // the piece starts before c ends
            if (head > EPS && head <= tol) later = Math.max(later, head)
            var tail = p.end - c.startTime         // the piece ends after c starts
            if (tail > EPS && tail <= tol) earlier = Math.max(earlier, tail)
        }
    }
    if (later > 0) return later
    for (var k = 0; k < pieces.length; k++)
        if (pieces[k].start - earlier < 0) return 0
    return -earlier
}

function allFit(pieces, clips) {
    for (var i = 0; i < pieces.length; i++)
        for (var j = 0; j < clips.length; j++) {
            var c = clips[j]
            if (c.trackId === pieces[i].trackId
                    && overlapLength(pieces[i].start, pieces[i].end, c.startTime, endOf(c)) > EPS)
                return false
        }
    return true
}

function plan(pieces, clips, lockedTracks, mode, fps) {
    var locked = new Set(lockedTracks || [])
    var tol = 0.5 / (fps > 0 ? fps : 25)
    var i, j, p, c

    for (i = 0; i < pieces.length; i++)
        if (locked.has(pieces[i].trackId)) return refused("Track " + pieces[i].trackId + " is locked.")

    var offset = snapOffset(pieces, clips, tol)
    var placed = pieces.map(function(q) { return { trackId: q.trackId, start: q.start + offset, end: q.end + offset } })
    if (allFit(placed, clips)) return result(true, "", offset, new Map())

    var T = Infinity
    for (i = 0; i < placed.length; i++) T = Math.min(T, placed[i].start)
    for (i = 0; i < placed.length; i++) {
        p = placed[i]
        for (j = 0; j < clips.length; j++) {
            c = clips[j]
            if (c.trackId !== p.trackId) continue
            var s = c.startTime + tol, e = endOf(c) - tol
            if ((T > s && T < e) || (p.start > s && p.start < e))
                return refused("No room: split the clip first (S).")
        }
    }
    if (mode !== "all" && mode !== "next") return refused("No room - turn on Push.")

    var units = buildUnits(clips, locked)
    var shifts = new Map()
    var shiftUnit = function(u, d) {
        for (var k = 0; k < u.clips.length; k++) shifts.set(u.clips[k].clipId, d)
    }

    if (mode === "all") {
        var moving = [], inMoving = new Set()
        units.forEach(function(u) {
            if (u.locked || inMoving.has(u)) return
            for (var k = 0; k < u.clips.length; k++)
                if (u.clips[k].startTime < T - tol) return
            inMoving.add(u)
            moving.push(u)
        })
        var movers = []
        for (i = 0; i < moving.length; i++) movers = movers.concat(moving[i].clips)
        var stays = clips.filter(function(x) { return !inMoving.has(units.get(x.clipId)) })
        if (!allFit(placed, stays))
            return refused("No room: a clip that does not move (it starts earlier, or is on a locked track) is in the way.")
        // the smallest whole number of frames that clears every piece
        var D = 0, again = true
        while (again) {
            again = false
            for (i = 0; i < placed.length; i++) {
                p = placed[i]
                for (j = 0; j < movers.length; j++) {
                    c = movers[j]
                    if (c.trackId !== p.trackId
                            || overlapLength(p.start, p.end, c.startTime + D, endOf(c) + D) <= EPS) continue
                    var next = Math.ceil((p.end - c.startTime) * fps - 1e-4) / fps
                    if (next <= D) next = D + 1 / fps
                    D = next
                    again = true
                }
            }
        }
        for (i = 0; i < moving.length; i++) shiftUnit(moving[i], D)
    } else {
        var need = new Map()     // unit -> missing seconds
        for (i = 0; i < placed.length; i++) {
            p = placed[i]
            var first = null
            for (j = 0; j < clips.length; j++) {
                c = clips[j]
                if (c.trackId === p.trackId && c.startTime >= p.start - tol
                        && (!first || c.startTime < first.startTime)) first = c
            }
            if (!first) continue
            var missing = p.end - first.startTime
            if (missing <= EPS) continue
            var unit = units.get(first.clipId)
            if (unit.locked) return refused("No room: the next clip is tied to a locked track.")
            need.set(unit, Math.max(need.get(unit) || 0, missing))
        }
        need.forEach(function(d, u) { shiftUnit(u, d) })
    }

    var problem = simulate(placed, clips, shifts)
    if (problem !== "")
        return refused(mode === "next" ? "No room: the next clip cannot move far enough (" + problem + ")."
                                       : "No room: " + problem + ".")
    return result(true, "", offset, shifts)
}

// "" or what the shifted timeline would break: an overlap that was not there
// before, clips changing places on a track, or a piece still not fitting.
function simulate(pieces, clips, shifts) {
    var moved = clips.map(function(c) {
        var d = shifts.get(c.clipId) || 0
        return { trackId: c.trackId, startTime: c.startTime + d, durationSeconds: c.durationSeconds }
    })
    if (!allFit(pieces, moved)) return "there is not enough free space"
    var byTrack = new Map()
    for (var i = 0; i < clips.length; i++) {
        if (!byTrack.has(clips[i].trackId)) byTrack.set(clips[i].trackId, [])
        byTrack.get(clips[i].trackId).push(i)
    }
    var problem = ""
    byTrack.forEach(function(rows) {
        for (var a = 0; a < rows.length && problem === ""; a++)
            for (var b = a + 1; b < rows.length; b++) {
                var x = clips[rows[a]], y = clips[rows[b]], mx = moved[rows[a]], my = moved[rows[b]]
                var before = Math.max(0, overlapLength(x.startTime, endOf(x), y.startTime, endOf(y)))
                var after = overlapLength(mx.startTime, endOf(mx), my.startTime, endOf(my))
                if (after > before + EPS || (x.startTime - y.startTime) * (mx.startTime - my.startTime) < 0) {
                    problem = "a clip would run into another one"
                    break
                }
            }
    })
    return problem
}

// ---- timelines inside this one whose own length changed -----------------------

// clips: the outer timeline's clip records; lengthOf(ref): the inner timeline's
// length now, seconds (0 = empty, < 0 = not there); mode as for plan().
// A clip that reached the inner end follows it, both ways; one whose end was
// cut only gets shorter when the inner one no longer reaches there; the cut is
// kept in nestedCut, and it gets back to it when the inner one is longer again. "all" and
// "off": what starts behind it moves by the same amount, on every unlocked
// track. "next": only the next clip, and only when there is no room.
// -> {changes: Map clipId -> {start, duration, cut}, lengths: Map clipId -> the new
//     nestedLength, cuts: Map clipId -> nestedCut to remember without a change, refused: [{clipId, reason}]}
// A refused clip stays as it was, its nestedLength too: it is tried again.
function followLengths(clips, lengthOf, lockedTracks, mode, fps) {
    var rate = fps > 0 ? fps : 25, tol = 0.5 / rate, frame = 1 / rate
    var locked = new Set(lockedTracks || [])
    var now = clips.map(function(c) { return Object.assign({}, c) })
    var out = { changes: new Map(), lengths: new Map(), cuts: new Map(), refused: [] }
    var todo = []
    now.forEach(function(c) {
        if (c.clipKind !== "timeline" || !(c.nestedLength > 0)) return
        var len = lengthOf(c.timelineRef), offset = c.sourceOffset || 0, sp = c.speed || 1
        var end = offset + c.durationSeconds * sp      // where it ends in the inner timeline
        // nothing left of it (or no such timeline): kept, it may come back
        if (!(len - offset >= frame - EPS) || Math.abs(len - c.nestedLength) <= EPS) return
        var follows = Math.abs(end - c.nestedLength) <= tol
        if (!follows && end <= len + tol) {
            out.lengths.set(c.clipId, len)
            // the inner end is just at the cut now: from here it would look uncut
            if (Math.abs(end - len) <= tol) out.cuts.set(c.clipId, end)
            return
        }
        // the cut it once had, when the inner timeline got shorter than that
        var cut = !follows ? end : c.nestedCut > end - tol ? c.nestedCut : 0
        var target = cut > 0 ? Math.min(len, cut) : len
        if (Math.abs(target - end) <= EPS) { out.lengths.set(c.clipId, len); return }
        todo.push({ c: c, len: len, delta: (target - end) / sp, cut: cut > len - tol ? cut : 0 })
    })
    while (todo.length > 0) {
        // those that end together change together (picture and sound)
        var end = Infinity
        todo.forEach(function(t) { end = Math.min(end, endOf(t.c)) })
        var group = todo.filter(function(t) { return endOf(t.c) <= end + tol })
        todo = todo.filter(function(t) { return group.indexOf(t) < 0 })
        var problem = followOne(now, group, locked, mode, tol, frame)
        group.forEach(function(t) {
            if (problem === "") { out.lengths.set(t.c.clipId, t.len); t.c.nestedCut = t.cut }
            else out.refused.push({ clipId: t.c.clipId, reason: problem })
        })
    }
    now.forEach(function(c, i) {
        if (Math.abs(c.startTime - clips[i].startTime) > EPS || Math.abs(c.durationSeconds - clips[i].durationSeconds) > EPS)
            out.changes.set(c.clipId, { start: c.startTime, duration: c.durationSeconds, cut: c.nestedCut || 0 })
    })
    return out
}

// Clips that get another length at their own start (a new speed). deltas: Map
// clipId -> seconds longer (+) or shorter (-); ripple: "all" / "track" = what is
// behind comes along, on every track / on the tracks of these clips; "off" = it stays.
// -> {ok, reason, changes: Map clipId -> {start, duration}}
function changeLengths(clips, deltas, ripple, lockedTracks, fps) {
    var rate = fps > 0 ? fps : 25, tol = 0.5 / rate, frame = 1 / rate, changes = new Map()
    var now = clips.map(function(c) { return Object.assign({}, c) })
    var locked = new Set(lockedTracks || [])
    var todo = now.filter(function(c) { return deltas.has(c.clipId) }).map(function(c) { return { c: c, delta: deltas.get(c.clipId) } })
    while (todo.length > 0) {
        // from the right: what moves then has its new length already; those that end together change together
        var end = -Infinity
        todo.forEach(function(t) { end = Math.max(end, endOf(t.c)) })
        var group = todo.filter(function(t) { return endOf(t.c) >= end - tol })
        todo = todo.filter(function(t) { return group.indexOf(t) < 0 })
        var why = followOne(now, group, locked, ripple === "all" ? "all" : ripple === "track" ? "track" : "none", tol, frame)
        if (why !== "") return { ok: false, reason: why, changes: changes }
    }
    now.forEach(function(c, i) {
        if (Math.abs(c.startTime - clips[i].startTime) > EPS || Math.abs(c.durationSeconds - clips[i].durationSeconds) > EPS)
            changes.set(c.clipId, { start: c.startTime, duration: c.durationSeconds })
    })
    return { ok: true, reason: "", changes: changes }
}

// One group of followLengths(); writes into `now` only when it returns "".
function followOne(now, group, locked, mode, tol, frame) {
    var grown = new Set(), delta = -Infinity, T = Infinity, i
    group.forEach(function(t) { grown.add(t.c.clipId); delta = Math.max(delta, t.delta) })
    var starts = new Map()
    now.forEach(function(c) { starts.set(c.clipId, c.startTime) })
    for (i = 0; i < group.length; i++) {
        var g = group[i].c, tied = g.hasTransition && starts.has(g.transitionOriginalBId)
        if (locked.has(g.trackId)) return "track " + g.trackId + " is locked"
        if (tied && Math.abs(group[i].delta - delta) > EPS) return "another clip ends at the same place"
        T = Math.min(T, tied ? starts.get(g.transitionOriginalBId) : endOf(g))
        // it must stay longer than its transitions
        var used = 0
        now.forEach(function(c) {
            if (c !== g && c.trackId === g.trackId) used += Math.max(0, overlapLength(g.startTime, endOf(g), c.startTime, endOf(c)))
        })
        if (g.durationSeconds + group[i].delta < used + frame - EPS) return "it is too short for its transitions now"
    }
    // the clips behind; without the changing ones a chain falls into its parts
    var units = buildUnits(now.filter(function(c) { return !grown.has(c.clipId) }), locked)
    var shifts = new Map()
    function shift(u, d) { u.clips.forEach(function(c) { shifts.set(c.clipId, d) }) }
    var tracks = new Set(group.map(function(t) { return t.c.trackId }))
    if (mode === "none") {
        // what is behind stays
    } else if (mode !== "next") {
        units.forEach(function(u) {
            if (mode === "track" && !u.clips.some(function(c) { return tracks.has(c.trackId) })) return
            if (!u.locked && u.clips.every(function(c) { return c.startTime >= T - tol })) shift(u, delta)
        })
    } else {
        group.forEach(function(t) {
            var b = t.c.hasTransition ? units.get(t.c.transitionOriginalBId) : null
            if (b) { if (!b.locked) shift(b, t.delta); return }
            var first = null
            now.forEach(function(c) {
                if (c.trackId === t.c.trackId && !grown.has(c.clipId) && c.startTime >= T - tol
                        && (!first || c.startTime < first.startTime)) first = c
            })
            var missing = first ? endOf(t.c) + t.delta - first.startTime : 0
            var u = missing > EPS ? units.get(first.clipId) : null
            if (u && !u.locked) shift(u, Math.max(shifts.get(first.clipId) || 0, missing))
        })
    }
    var deltas = new Map()
    group.forEach(function(t) { deltas.set(t.c.clipId, t.delta) })
    function moved() {
        return now.map(function(c) {
            return { trackId: c.trackId, startTime: c.startTime + (shifts.get(c.clipId) || 0),
                     durationSeconds: c.durationSeconds + (deltas.get(c.clipId) || 0) }
        })
    }
    var after = moved()
    if (clash(now, after)) {
        // shorter, and something is in the way of closing the gap: it stays
        if (delta > 0 || group.some(function(t) { return t.c.hasTransition })) return "there is no room for its new length"
        shifts = new Map()
        after = moved()
        if (clash(now, after)) return "there is no room for its new length"
    }
    // a transition must keep its overlap (a tied clip that could not move)
    for (i = 0; i < now.length; i++) {
        var a = now[i]
        if (!a.hasTransition || !starts.has(a.transitionOriginalBId)) continue
        var dEnd = (shifts.get(a.clipId) || 0) + (deltas.get(a.clipId) || 0)
        if (Math.abs(dEnd - (shifts.get(a.transitionOriginalBId) || 0)) > 1e-5) return "its transition cannot move"
    }
    now.forEach(function(c, n) {
        c.startTime = after[n].startTime
        c.durationSeconds = after[n].durationSeconds
    })
    return ""
}

// Do clips on a track overlap more than before, or change places?
// `skip` (optional): pairs that may, "id|id" both ways.
function clash(before, after, skip) {
    for (var a = 0; a < before.length; a++)
        for (var b = a + 1; b < before.length; b++) {
            var x = before[a], y = before[b], mx = after[a], my = after[b]
            if (x.trackId !== y.trackId || (skip && (skip.has(x.clipId + "|" + y.clipId) || skip.has(y.clipId + "|" + x.clipId)))) continue
            var was = Math.max(0, overlapLength(x.startTime, endOf(x), y.startTime, endOf(y)))
            var is = overlapLength(mx.startTime, endOf(mx), my.startTime, endOf(my))
            if (is > was + EPS || (x.startTime - y.startTime) * (mx.startTime - my.startTime) < 0) return true
        }
    return false
}

// ---- the right clip of a transition slides over the left one --------------------

// The clip `pairs[0].b` moves by `delta` seconds (negative: onto the left one, to
// the left), with everything tied to it by links and transitions. In and out
// points never change. pairs: [{a, b}] = the transition(s) this is about (picture
// and sound). ripple: "off" = what is behind stays; "track" = what is behind on
// the same track(s) comes along, with its links; "all" = on every track.
// Clips on locked tracks, and what is behind them on their track, stay.
// -> {ok, reason, shifts: Map clipId -> seconds}
function slide(clips, pairs, delta, ripple, lockedTracks) {
    var no = function(why) { return { ok: false, reason: why, shifts: new Map() } }
    var left = new Set(), skip = new Set(), byId = new Map()
    clips.forEach(function(c) { byId.set(c.clipId, c) })
    pairs.forEach(function(p) { left.add(p.a); skip.add(p.a + "|" + p.b) })
    var units = buildUnits(clips.filter(function(c) { return !left.has(c.clipId) }), new Set(lockedTracks || []))
    var moving = new Set(), tracks = new Set()
    for (var i = 0; i < pairs.length; i++) {
        var own = units.get(pairs[i].b)
        if (own.locked) return no("the right clip is tied to a locked track")
        moving.add(own)
        tracks.add(byId.get(pairs[i].b).trackId)
    }
    var must = new Set(moving), T = byId.get(pairs[0].b).startTime, eps = 1e-4
    must.forEach(function(u) { u.clips.forEach(function(c) { tracks.add(c.trackId) }) })
    if (ripple === "track" || ripple === "all") {
        units.forEach(function(u) {
            if (u.locked || !u.clips.every(function(c) { return c.startTime >= T - eps })) return
            if (ripple === "all" || u.clips.some(function(c) { return tracks.has(c.trackId) })) moving.add(u)
        })
        // behind a clip that has to stay everything stays
        for (var again = true; again;) {
            again = false
            clips.forEach(function(c) {
                var u = units.get(c.clipId)
                if (!u || !moving.has(u) || must.has(u)) return
                var held = clips.some(function(x) {
                    return x.trackId === c.trackId && !left.has(x.clipId) && !moving.has(units.get(x.clipId))
                           && x.startTime >= T - eps && x.startTime < c.startTime
                })
                if (held) { moving.delete(u); again = true }
            })
        }
    }
    var shifts = new Map()
    moving.forEach(function(u) { u.clips.forEach(function(c) { shifts.set(c.clipId, delta) }) })
    var after = clips.map(function(c) {
        return { trackId: c.trackId, startTime: c.startTime + (shifts.get(c.clipId) || 0), durationSeconds: c.durationSeconds }
    })
    if (after.some(function(c) { return c.startTime < -EPS })) return no("there is no room before the right clip")
    if (clash(clips, after, skip)) return no(delta < 0 ? "a clip on another track is in the way" : "there is no room behind the right clip")
    return { ok: true, reason: "", shifts: shifts }
}
