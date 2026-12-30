.pragma library

// Timelines as clips of other timelines: who uses whom, what may go into what,
// and the clip list the engine builds the inner timeline from. Pure: nothing is
// written. Tested by tests/unit/tst_nestedtimelines.cpp.
//
// A timeline here is a TimelineStore item: {id, name, settings: {width, height,
// fps}, state: {tracks, clips, masterVolume}}; `items` is the store's Map id ->
// item. A clip that is a timeline has clipKind "timeline" and timelineRef = id.

function isNested(c) { return c.clipKind === "timeline" }
function clipsOf(item) { return (item && item.state && item.state.clips) || [] }

// The timelines directly inside this one, each once.
function innerIds(item) {
    var out = []
    clipsOf(item).forEach(function(c) {
        if (isNested(c) && c.timelineRef && out.indexOf(c.timelineRef) < 0) out.push(c.timelineRef)
    })
    return out
}

// Is `target` the timeline `from` itself, or inside it at any depth?
function contains(items, from, target) {
    var seen = new Set(), todo = [from]
    while (todo.length > 0) {
        var id = todo.pop()
        if (id === target) return true
        if (seen.has(id)) continue
        seen.add(id)
        todo = todo.concat(innerIds(items.get(id)))
    }
    return false
}

// Where a timeline is used directly: [{id, name, count}] (count: places; the
// linked picture and sound of one place count once).
function usersOf(items, id) {
    var out = []
    items.forEach(function(item) {
        var n = 0
        clipsOf(item).forEach(function(c) {
            if (isNested(c) && c.timelineRef === id && !(c.isLinked && c.hasAudio && !c.hasVideo)) n++
        })
        if (n > 0) out.push({ id: item.id, name: item.name, count: n })
    })
    return out
}

// "" or why the timeline cannot be deleted. `deleted`: ids that go with it.
function deleteProblem(items, id, deleted) {
    var users = usersOf(items, id).filter(function(u) { return !deleted || deleted.indexOf(u.id) < 0 })
    if (users.length === 0) return ""
    return "\"" + items.get(id).name + "\" is used in " + users.map(function(u) {
        return "\"" + u.name + "\"" + (u.count > 1 ? " (" + u.count + " times)" : "")
    }).join(", ") + ". Remove it there first."
}

// Every timeline tied to this one through any number of levels, in both
// directions, itself included: these must have the same size and frame rate.
function connected(items, id) {
    var found = new Set([id]), grew = true
    while (grew) {
        grew = false
        items.forEach(function(item) {
            innerIds(item).forEach(function(inner) {
                if (!items.has(inner) || found.has(item.id) === found.has(inner)) return
                found.add(item.id)
                found.add(inner)
                grew = true
            })
        })
    }
    var out = []
    items.forEach(function(item) { if (found.has(item.id)) out.push(item.id) })
    return out
}

// Frames per second as the engine reads the text (FrameRate.h): "23.98",
// "23.976" and "24000/1001" are the same rate, 24 is not. 0 = not known.
function rateOf(fps) {
    var m = /^\s*(\d+)\s*\/\s*(\d+)\s*$/.exec(String(fps))
    var v = m ? Number(m[1]) / Number(m[2]) : Number(String(fps).replace(",", "."))
    if (!(v > 0) || !isFinite(v)) return 0
    var bases = [24, 30, 48, 60, 120]
    for (var i = 0; i < bases.length; i++)
        if (Math.abs(v - bases[i] * 1000 / 1001) < 0.0105) return bases[i] * 1000 / 1001
    return Math.round(v * 1000) / 1000
}
// {w, h, rate} with the even size the canvas really gets, or null (Automatic).
function canvasOf(settings) {
    var s = settings || {}, w = Number(s.width), h = Number(s.height), r = rateOf(s.fps)
    if (!(w > 0) || !(h > 0) || !r) return null
    return { w: w + w % 2, h: h + h % 2, rate: r }
}
function sameCanvas(a, b) { return a.w === b.w && a.h === b.h && Math.abs(a.rate - b.rate) < 1e-6 }
function canvasText(c) { return c.w + "x" + c.h + ", " + Math.round(c.rate * 100) / 100 + " fps" }

// The end of the last clip in seconds.
function lengthOf(item) {
    var end = 0
    clipsOf(item).forEach(function(c) { end = Math.max(end, c.startTime + c.durationSeconds) })
    return end
}
// Has it any picture / sound? (Hidden and muted tracks count: they can be
// switched on again.)
function hasPicture(item) { return clipsOf(item).some(function(c) { return c.hasVideo === true }) }
function hasSound(item) { return clipsOf(item).some(function(c) { return c.hasAudio === true }) }

// What is in it, for Clip Information. Clips count as rows of the timeline.
function counts(item) {
    var n = { videoTracks: 0, audioTracks: 0, video: 0, audio: 0, titles: 0, timelines: 0, transitions: 0, effects: 0, grades: 0 }
    ;((item && item.state && item.state.tracks) || []).forEach(function(t) { n[t.type === "video" ? "videoTracks" : "audioTracks"]++ })
    clipsOf(item).forEach(function(c) {
        var soundHalf = c.isLinked && c.hasAudio && !c.hasVideo
        if (c.clipKind === "title") n.titles++
        else if (isNested(c)) { if (!soundHalf) n.timelines++ }
        else n[c.hasVideo ? "video" : "audio"]++
        if (c.hasTransition && !soundHalf) n.transitions++
        var fx = []
        try { fx = typeof c.effects === "string" ? JSON.parse(c.effects || "[]") : c.effects || [] } catch (e) {}
        if (fx.some(function(f) { return f.type === "grade" })) n.grades++
        if (fx.some(function(f) { return f.type !== "grade" })) n.effects++
    })
    return n
}

// May timeline `innerId` be put into `outerId`?
// -> {ok, reason, takeCanvas}: takeCanvas = the outer one is still Automatic and
// has to take over the inner one's size and rate first.
function check(items, outerId, innerId) {
    var no = function(reason) { return { ok: false, reason: reason, takeCanvas: false } }
    var outer = items.get(outerId), inner = items.get(innerId)
    if (!outer || !inner) return no("This timeline does not exist any more.")
    if (outerId === innerId) return no("A timeline cannot be put into itself.")
    if (contains(items, innerId, outerId))
        return no("\"" + inner.name + "\" already contains \"" + outer.name + "\".")
    if (lengthOf(inner) <= 0) return no("\"" + inner.name + "\" is empty.")
    var ci = canvasOf(inner.settings), co = canvasOf(outer.settings)
    if (!ci) return no("\"" + inner.name + "\" has no size and frame rate yet: open it once, or set them.")
    if (!co) return { ok: true, reason: "", takeCanvas: true }
    if (!sameCanvas(ci, co))
        return no("\"" + inner.name + "\" is " + canvasText(ci) + ", \"" + outer.name + "\" is " + canvasText(co)
                  + ". They must be the same.")
    return { ok: true, reason: "", takeCanvas: false }
}

// ---- timelines of other projects ("linked": looked at, never written) --------

// A file name in a clip's effects (LUT, picture) that is relative to `dir`, the
// folder of the project it comes from, made absolute.
function absoluteAssets(effects, dir) {
    var list
    try { list = typeof effects === "string" ? JSON.parse(effects || "[]") : effects } catch (e) { return effects }
    var changed = false
    function walk(o) {
        if (!o || typeof o !== "object") return
        Object.keys(o).forEach(function(k) {
            var v = o[k]
            if ((k === "location" || k === "lut-file" || k === "lut") && typeof v === "string") {
                if (v !== "" && v[0] !== "/") { o[k] = dir + "/" + v; changed = true }
            } else walk(v)
        })
    }
    if (typeof effects !== "string") list = JSON.parse(JSON.stringify(list || []))
    walk(list)
    return !changed ? effects : typeof effects === "string" ? JSON.stringify(list) : list
}

// The objects of the recordings that a clip of another project uses (ObjectLinks.h) are that
// project's: what is needed of them is written into the clip. `objects`: that project's.
function withObjects(effects, objects, dir, paths) {
    function located(path) { return paths && paths[plainPath(path)] || path }
    if (!effects || !objects || !objects.length || String(typeof effects === "string" ? effects : JSON.stringify(effects)).indexOf('"object"') < 0) return effects
    var list = JSON.parse(typeof effects === "string" ? effects : JSON.stringify(effects))
    function layers(id) {
        var o = objects.find(function(x) { return x.id === id })
        return !o ? null : { media: located(o.media), fine: o.fine === true, layers: (o.layers || []).map(function(l) {
            var out = { file: dir + "/" + l.file }
            if (l.fine) out.fine = dir + "/" + l.fine
            return out
        }) }
    }
    list.forEach(function(e) {
        ;(e.nodes || []).forEach(function(n) {
            var m = n.params ? n.params.objectMask : null, o = m && m.object ? layers(m.object) : null
            if (o) n.params.objectMask = { layers: o.layers, grow: m.grow || 0, soft: m.soft || 0, invert: m.invert === true, fine: o.fine && m.fine !== false }
        })
        var t = e.follow && e.follow.object ? layers(e.follow.object) : null
        if (t) { e.follow = Object.assign({}, e.follow, { track: { media: t.media, layers: t.layers } }); delete e.follow.object }
    })
    return typeof effects === "string" ? JSON.stringify(list) : list
}

// The store items of a linked timeline: itself under the id `linkId`, the ones
// inside it as "<linkId>:<their id>". `link`: {project, timelineId, paths: {old:
// new} source files that were located here}; its other fields are the caller's. `read(link, dir)`: the other project, {key (the same
// for the same file), dir (its folder), timelines (as in the project file)} or
// null; `dir` is the folder of the project the link is in ("" = the open one).
// `above`: keys of the projects around it, the open one first.
// -> {items: [], reason: "" or why there is none}
function linkedItems(linkId, link, read, above, dir) {
    var no = function(reason) { return { items: [], reason: reason } }
    var p = read(link, dir || "")
    if (!p) return no("The project file was not found.")
    if ((above || []).indexOf(p.key) >= 0) return no("The two projects would contain each other.")
    var byId = new Map(), links = new Map(), out = [], problem = ""
    ;((p.timelines && p.timelines.items) || []).forEach(function(t) { byId.set(t.id, t) })
    ;((p.timelines && p.timelines.linked) || []).forEach(function(l) { links.set(l.id, l) })
    if (!byId.has(link.timelineId)) return no("The timeline is no longer in that project.")
    var name = function(id) { return id === link.timelineId ? linkId : linkId + ":" + id }
    var seen = new Set([link.timelineId]), todo = [link.timelineId]
    while (todo.length > 0) {
        var t = byId.get(todo.pop())
        innerIds(t).forEach(function(id) {
            if (seen.has(id)) return
            seen.add(id)
            if (byId.has(id)) { todo.push(id); return }
            if (!links.has(id)) return          // gone there too: shown as missing here
            var r = linkedItems(name(id), links.get(id), read, (above || []).concat([p.key]), p.dir)
            if (r.reason.indexOf("contain each other") >= 0) problem = r.reason
            out = out.concat(r.items)
        })
        var state = Object.assign({}, t.state, { clips: clipsOf(t).map(function(c) {
            // bin ids are the other project's own
            var o = Object.assign({}, c, { sourceItemId: "", waveformPath: "" })
            if (isNested(c)) o.timelineRef = name(c.timelineRef)
            var located = c.itemPath && link.paths ? link.paths[plainPath(c.itemPath)] : undefined
            if (located) o.itemPath = located
            if (c.effects) o.effects = withObjects(absoluteAssets(c.effects, p.dir), p.objects, p.dir, link.paths)
            return o
        }) })
        if (state.timelineGrade) state.timelineGrade = absoluteAssets(state.timelineGrade, p.dir)
        out.push({ id: name(t.id), name: t.name, comment: t.comment || "", settings: t.settings, view: t.view, state: state, linked: linkId })
    }
    return problem !== "" ? no(problem) : { items: out, reason: "" }
}

// "file:///a%20b.mov" -> "/a b.mov"
function plainPath(path) {
    if (path.indexOf("file://") !== 0) return path
    try { return decodeURIComponent(path.substring(7)) } catch (e) { return path.substring(7) }
}

function isLinked(item) { return !!(item && item.linked) }

// A text that differs when what is seen or heard of the linked timeline does
// (not its zoom, scroll position or name).
function linkedState(list) {
    return JSON.stringify(list.map(function(t) {
        var s = t.settings || {}, st = t.state || {}
        return [t.id, s.width, s.height, s.fps, st.tracks || [], st.masterVolume, st.timelineGrade || [], clipsOf(t).map(function(c) {
            return Object.assign({}, c, { xPos: 0 })
        })]
    }))
}

// ---- the engine's clip list -------------------------------------------------

// The grade of a whole timeline (TimelinePanel.timelineGrade), or null.
function gradeOf(item) {
    var l = item && item.state && item.state.timelineGrade
    return l && l.length > 0 ? l[0] : null
}
// The effects of a clip that is that timeline: its grade in front, as the entry
// ClipEffects::flatten() knows. Only for the engine, never stored.
function withInnerGrade(effects, grade) {
    if (!grade || !grade.nodes || !grade.nodes.length) return effects || ""
    var list = []
    try { list = effects ? JSON.parse(effects) : [] } catch (e) {}
    return JSON.stringify([Object.assign({}, grade, { type: "timelinegrade", id: "@timeline" })].concat(list))
}
function engineEffects(items, c) {
    return c.hasVideo ? withInnerGrade(c.effects, gradeOf(items.get(c.timelineRef))) : c.effects || ""
}

// Which tracks are heard and seen, by the rules of the live timeline:
// Map trackId -> {silenced, volume, pan}.
function trackStates(state) {
    var tracks = (state && state.tracks) || [], map = new Map()
    var solo = tracks.some(function(t) { return t.type === "audio" && t.solo === true })
    tracks.forEach(function(t) {
        map.set(t.trackId, {
            silenced: t.type === "video" ? t.hidden === true : (t.muted === true || (solo && t.solo !== true)),
            volume: t.volume !== undefined ? t.volume : 1.0,
            pan: t.pan !== undefined ? t.pan : 0.0
        })
    })
    return map
}

// A title that follows an object needs the clips under it, those of hidden tracks too, which are
// not in an engine's list. Written into the title's entry of the list, else nothing.
function under(c, clips) {
    if (c.clipKind !== "title" || String(c.effects || "").indexOf('"follow"') < 0) return {}
    return { under: clips.filter(function(o) {
        return !o.clipKind && o.hasVideo && o.startTime < c.startTime + c.durationSeconds && o.startTime + o.durationSeconds > c.startTime
    }).map(function(o) {
        return { trackId: o.trackId, itemPath: o.itemPath || "", startTime: o.startTime, durationSeconds: o.durationSeconds, sourceOffset: o.sourceOffset || 0,
                 speed: o.speed || 1, hasVideo: true, clipKind: "", effects: typeof o.effects === "string" ? o.effects : JSON.stringify(o.effects || []) }
    }) }
}

// The clips of a timeline for a "timeline" clip's nestedClips (NestedSource.h),
// inner timelines filled in at every depth. Hidden and muted tracks are left
// out. A circle or a missing timeline (a damaged file) gives an empty list
// there, never an endless one. `above`: ids of the timelines around it.
function engineClips(items, id, above) {
    var item = items.get(id), path = (above || []).concat([id])
    if (!item || (above || []).indexOf(id) >= 0) return []
    var state = item.state || {}, tracks = trackStates(state)
    var master = state.masterVolume !== undefined ? state.masterVolume : 1.0
    var out = []
    clipsOf(item).forEach(function(c) {
        var t = tracks.get(c.trackId)
        if (t && t.silenced) return
        var o = {
            clipId: c.clipId, trackId: c.trackId, itemPath: c.itemPath || "",
            startTime: c.startTime, durationSeconds: c.durationSeconds, sourceOffset: c.sourceOffset || 0,
            speed: c.speed || 1, hasVideo: c.hasVideo || false, hasAudio: c.hasAudio || false,
            trackVolume: Math.min(10, (t ? t.volume : 1.0) * master), trackPan: t ? t.pan : 0.0,
            hasTransition: c.hasTransition || false, transitionDuration: c.transitionDuration || 0,
            transitionType: c.transitionType || "", transitionBorder: c.transitionBorder || 0,
            transitionInvert: c.transitionInvert || false,
            effects: isNested(c) ? engineEffects(items, c) : c.effects || "", clipKind: c.clipKind || "", titleParams: c.titleParams || ""
        }
        if (isNested(c)) o.nestedClips = engineClips(items, c.timelineRef, path)
        Object.assign(o, under(c, clipsOf(item)))
        out.push(o)
    })
    return out
}

// ---- looking into such a list -------------------------------------------------

// The source files used between `from` and `to` (seconds), each once, at every depth.
function mediaPaths(clips, from, to) {
    var out = []
    function add(p) { if (p && out.indexOf(p) < 0) out.push(p) }
    clips.forEach(function(c) {
        var a = Math.max(from, c.startTime), b = Math.min(to, c.startTime + c.durationSeconds)
        if (b - a <= 1e-6 || c.clipKind === "title") return
        var media = function(t) { return (c.sourceOffset || 0) + (t - c.startTime) * (c.speed || 1) }
        if (isNested(c)) mediaPaths(c.nestedClips || [], media(a), media(b)).forEach(add)
        else add(c.itemPath)
    })
    return out
}

// The file seen at `t` (seconds): {path, seconds in it, from: where its used
// part begins}, or null. The topmost picture; titles are looked through.
function pictureAt(clips, t) {
    var best = null, bestTrack = -1
    clips.forEach(function(c) {
        if (!c.hasVideo || c.clipKind === "title" || t < c.startTime - 1e-6 || t >= c.startTime + c.durationSeconds - 1e-6) return
        var track = parseInt(String(c.trackId).substring(1)) || 0
        // in a transition the clip that comes in
        if (track < bestTrack || (track === bestTrack && best && best.at > c.startTime)) return
        var off = c.sourceOffset || 0, sec = off + Math.max(0, t - c.startTime) * (c.speed || 1)
        var p = isNested(c) ? pictureAt(c.nestedClips || [], sec) : c.itemPath ? { path: c.itemPath, seconds: sec, from: off } : null
        if (!p) return
        best = { path: p.path, seconds: p.seconds, from: p.from, at: c.startTime }
        bestTrack = track
    })
    return best
}
