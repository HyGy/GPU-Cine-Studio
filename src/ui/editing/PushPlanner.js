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
