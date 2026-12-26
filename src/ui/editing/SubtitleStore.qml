import QtQuick
import VideoEditor 1.0
import "SubtitlePlanner.js" as Plan

// The subtitle tracks of the open timeline. They are part of its state (saved
// and undone with it: records() / setRecords()); a timeline has none until the
// user makes one. One of them at most is shown on the Project Monitor.
// track = { id, name, hidden, locked, look, gone: [keys], lines: [line] }
// line = { id, s, e (seconds), text, key ("" = the user's own), ds, de (moved by), edited }
// Objects are never changed in place.
QtObject {
    id: store
    property var timeline: null             // TimelinePanel
    property var tracks: []
    readonly property var shown: tracks.filter(function(t) { return !t.hidden })[0] || null
    // while a slider of the look window moves
    property var trying: null               // { id, look }
    readonly property var shownLook: !shown ? ({}) : trying && trying.id === shown.id ? trying.look : shown.look
    function textAt(t) { var l = shown ? Plan.at(shown.lines, t) : null; return l ? l.text : "" }

    // ---- selection: lines of one track; never together with clips
    property string selectedTrack: ""
    property var selected: []
    function select(trackId, ids) {
        if (ids.length > 0) { timeline.selectOnly(""); timeline.clearTransitionSelection() }
        selectedTrack = ids.length > 0 ? trackId : ""
        selected = ids
    }

    // ---- as stored: always the same keys in the same order
    function lineRecord(l) {
        return { id: String(l.id), s: Number(l.s) || 0, e: Number(l.e) || 0, text: String(l.text || ""), key: String(l.key || ""),
                 ds: Number(l.ds) || 0, de: Number(l.de) || 0, edited: l.edited === true }
    }
    function record(t) {
        var d = defaultLook(), k = t.look || {}, look = {}
        Object.keys(d).forEach(function(n) { look[n] = k[n] !== undefined ? k[n] : d[n] })
        return { id: String(t.id), name: String(t.name || ""), hidden: t.hidden === true, locked: t.locked === true, look: look,
                 gone: (t.gone || []).map(String), lines: (t.lines || []).map(lineRecord) }
    }
    function records(list) { return (list || tracks).map(record) }
    function setRecords(list) {
        tracks = records(list || [])
        trying = null
        var t = track(selectedTrack)
        var left = t ? selected.filter(function(id) { return t.lines.some(function(l) { return l.id === id }) }) : []
        if (left.length !== selected.length) { selected = left; if (left.length === 0) selectedTrack = "" }
    }
    function defaultLook() { return root.transcripts.defaultLook }

    function track(id) { return tracks.filter(function(t) { return t.id === id })[0] || null }
    function line(trackId, id) { var t = track(trackId); return t ? t.lines.filter(function(l) { return l.id === id })[0] || null : null }
    function title(t) { return t.name !== "" ? t.name : "Subtitles " + t.id.slice(1) }
    function newId(prefix, list) {
        return prefix + (list.reduce(function(m, x) { return Math.max(m, parseInt(x.id.slice(prefix.length)) || 0) }, 0) + 1)
    }
    function withIds(lines) {
        var n = lines.reduce(function(m, l) { return Math.max(m, l.id ? parseInt(l.id.slice(1)) || 0 : 0) }, 0)
        return lines.map(function(l) { return l.id ? l : Object.assign({ id: "L" + (++n) }, l) })
    }
    // One undo step. next: the tracks, or null = nothing to do
    function step(label, next) {
        if (next === null) return false
        timeline.beginUndoableEdit()
        setRecords(next)
        timeline.commitUndoableEdit(label)
        return true
    }
    function changed(id, change) { return tracks.map(function(t) { return t.id === id ? Object.assign({}, t, change) : t }) }
    function free(id) { var t = track(id); return t && !t.locked ? t : null }

    // ---- tracks
    function add(name, lines) {
        var id = newId("S", tracks)
        var t = { id: id, name: name || "", hidden: false, locked: false, look: root.transcripts.look, gone: [], lines: withIds(lines || []) }
        step(lines && lines.length ? "Create Subtitles" : "Add Subtitle Track", tracks.map(function(x) { return Object.assign({}, x, { hidden: true }) }).concat([t]))
        return id
    }
    function removeTrack(id) { return track(id) ? step("Delete Subtitle Track", tracks.filter(function(t) { return t.id !== id })) : false }
    function rename(id, name) { var t = track(id); return t && t.name !== name ? step("Rename Subtitle Track", changed(id, { name: name })) : false }
    function setLocked(id, on) { var t = track(id); return t && t.locked !== on ? step(on ? "Lock Subtitle Track" : "Unlock Subtitle Track", changed(id, { locked: on })) : false }
    function setHidden(id, hidden) {
        var t = track(id)
        if (!t || t.hidden === hidden) return false
        return step(hidden ? "Hide Subtitles" : "Show Subtitles", tracks.map(function(x) {
            return x.id === id ? Object.assign({}, x, { hidden: hidden }) : hidden ? x : Object.assign({}, x, { hidden: true })
        }))
    }
    function tryLook(id, change) { var t = track(id); trying = { id: id, look: Object.assign({}, trying && trying.id === id ? trying.look : t.look, change) } }
    function setLook(id, change) {
        var t = track(id)
        if (!t) return false
        var look = Object.assign({}, t.look, trying && trying.id === id ? trying.look : {}, change)
        trying = null
        return JSON.stringify(look) !== JSON.stringify(t.look) ? step("Subtitle Look", changed(id, { look: look })) : false
    }

    // ---- from the transcripts
    function made() { return Plan.make(timeline.heardClips(), function(p) { var t = root.transcripts.of(p); return t ? t.lines : [] }, timeline.projectFps()) }
    // -> files that are heard on the timeline and have no text
    function without() {
        var out = []
        timeline.heardClips().forEach(function(c) { if (!root.transcripts.of(c.path) && out.indexOf(c.path) < 0) out.push(c.path) })
        return out
    }
    function missingText(n) { return n + (n === 1 ? " file has" : " files have") + " no transcript yet" }
    // -> { id } or { why }
    function create(name) {
        var lines = Plan.tidy(made(), timeline.projectFps()), n = without().length
        if (lines.length === 0)
            return { why: n > 0 ? "There is nothing to make subtitles from: " + missingText(n) + ". Timeline > Transcribe the Timeline's Clips makes them."
                                : "Nothing is said in the clips of this timeline." }
        return { id: add(name, lines), missing: n }
    }
    // -> { changed, lost } or { why }
    function update(id) {
        var t = free(id)
        if (!t) return { why: "The subtitle track is locked." }
        var r = Plan.update(made(), t.lines, t.gone, timeline.projectFps())
        var next = records(changed(id, { lines: withIds(r.lines) }))
        var differs = JSON.stringify(next) !== JSON.stringify(records())
        if (differs) step("Update Subtitles", next)
        return { changed: differs, lost: r.lost, missing: without().length }
    }
    function createFromMenu() {
        var r = create("")
        timeline.showTimelineNotice(r.why ? r.why : r.missing > 0 ? "The subtitles are ready, but " + missingText(r.missing) + ". Transcribe, then Update the track." : "The subtitles are ready.")
    }
    function updateFromMenu(id) {
        var r = update(id)
        timeline.showTimelineNotice(r.why ? r.why : (r.changed ? "The subtitles follow the clips again." : "The subtitles were up to date.")
            + (r.lost > 0 ? " " + r.lost + " corrected line(s) were left out: their words are not on the timeline any more." : "")
            + (r.missing > 0 ? " " + missingText(r.missing) + "." : ""))
    }

    // ---- lines
    function setLines(id, label, fn) {
        var t = free(id)
        if (!t) return false
        var r = fn(t.lines.slice(), t)
        if (!r) return false
        var next = Object.assign({ lines: r.lines || r }, r.gone ? { gone: r.gone } : {})
        next.lines.sort(function(a, b) { return a.s - b.s })
        next.lines = withIds(next.lines)
        return step(label, changed(id, next))
    }
    // The free time around a line (or a place): { from, to }
    function room(trackId, id, t) {
        var lines = track(trackId).lines, from = 0, to = 1e9, me = line(trackId, id), at = me ? me.s : t
        lines.forEach(function(l) {
            if (l.id === id) return
            if (l.s <= at + 1e-6) from = Math.max(from, l.e); else to = Math.min(to, l.s)
        })
        return { from: from, to: to }
    }
    function place(trackId, id, s, e) {
        var was = line(trackId, id), fps = timeline.projectFps()
        if (!was) return false
        s = Plan.frame(s, fps); e = Plan.frame(e, fps)
        var r = room(trackId, id)
        if (s < r.from - 1e-6 || e > r.to + 1e-6 || e - s < 0.5 / fps || Math.abs(s - was.s) + Math.abs(e - was.e) < 1e-6) return false
        return setLines(trackId, Math.abs((e - s) - (was.e - was.s)) < 1e-6 ? "Move Subtitle" : "Trim Subtitle", function(l) {
            return l.map(function(x) { return x.id === id ? Object.assign({}, x, { s: s, e: e, ds: x.key ? x.ds + s - x.s : 0, de: x.key ? x.de + e - x.e : 0 }) : x })
        })
    }
    function setText(trackId, id, text) {
        var was = line(trackId, id)
        text = text.replace(/\r/g, "").trim()
        if (!was || was.text === text) return false
        if (text === "") return removeLines(trackId, [id])
        return setLines(trackId, "Edit Subtitle", function(l) { return l.map(function(x) { return x.id === id ? Object.assign({}, x, { text: text, edited: true }) : x }) })
    }
    function removeLines(trackId, ids) {
        return setLines(trackId, ids.length > 1 ? "Delete Subtitles" : "Delete Subtitle", function(l, t) {
            var keys = [], left = l.filter(function(x) { return ids.indexOf(x.id) < 0 })
            if (left.length === l.length) return null
            l.forEach(function(x) { if (x.key && ids.indexOf(x.id) >= 0 && !left.some(function(y) { return y.key === x.key }) && t.gone.indexOf(x.key) < 0) keys.push(x.key) })
            return { lines: left, gone: t.gone.concat(keys) }
        })
    }
    // -> its id, "" = no room
    function addLine(trackId, t, text) {
        var fps = timeline.projectFps(), s = Math.floor(t * fps + 1e-6) / fps
        if (!free(trackId) || Plan.at(track(trackId).lines, s + 0.001)) return ""
        var e = Math.min(s + 2, room(trackId, "", s).to), id = newId("L", track(trackId).lines)
        if (e - s < 1.5 / fps) return ""
        return setLines(trackId, "Add Subtitle", function(l) { return l.concat([{ id: id, s: s, e: e, text: text }]) }) ? id : ""
    }
    function canSplit(trackId, id, t) {
        var l = line(trackId, id), f = 0.5 / timeline.projectFps()
        return !!l && !!free(trackId) && t > l.s + f && t < l.e - f
    }
    function split(trackId, id, t) {
        if (!canSplit(trackId, id, t)) return false
        var at = Plan.frame(t, timeline.projectFps())
        return setLines(trackId, "Split Subtitle", function(l) {
            var x = l.filter(function(y) { return y.id === id })[0]
            // the words by time, at the nearest space
            var want = x.text.length * (at - x.s) / (x.e - x.s), cut = -1
            for (var i = 1; i < x.text.length; i++) if (/\s/.test(x.text[i]) && (cut < 0 || Math.abs(i - want) < Math.abs(cut - want))) cut = i
            var a = cut < 0 ? x.text : x.text.slice(0, cut).trim(), b = cut < 0 ? x.text : x.text.slice(cut).trim()
            return l.filter(function(y) { return y.id !== id }).concat([
                Object.assign({}, x, { e: at, de: x.key ? x.de + at - x.e : 0, text: a, edited: true }),
                Object.assign({}, x, { id: undefined, s: at, ds: x.key ? x.ds + at - x.s : 0, text: b, edited: true })])
        })
    }
    function after(trackId, id) { var l = track(trackId) ? track(trackId).lines : []; for (var i = 0; i < l.length - 1; i++) if (l[i].id === id) return l[i + 1]; return null }
    function merge(trackId, id) {
        var b = after(trackId, id)
        if (!b) return false
        return setLines(trackId, "Merge Subtitles", function(l, t) {
            return { lines: l.filter(function(x) { return x.id !== b.id }).map(function(x) {
                         return x.id === id ? Object.assign({}, x, { e: b.e, de: x.key ? x.de + b.e - x.e : 0, text: x.text + " " + b.text, edited: true }) : x }),
                     gone: b.key && !l.some(function(x) { return x.id !== b.id && x.key === b.key }) ? t.gone.concat([b.key]) : t.gone }
        })
    }

    // ---- .srt
    function load(path) {
        var r = Speech.readSubtitles(path, true), fps = timeline.projectFps()
        if (!r.ok) { timeline.showTimelineNotice(r.message); return "" }
        var name = path.slice(path.lastIndexOf("/") + 1).replace(/\.[^.]*$/, "")
        return add(name, Plan.tidy(r.lines.map(function(l) { return { s: Plan.frame(l.s, fps), e: Plan.frame(l.e, fps), text: l.text } }), fps))
    }
    function save(id, path) {
        var why = Speech.writeSubtitles(path, track(id).lines)
        timeline.showTimelineNotice(why === "" ? "Saved: " + path : why)
    }

    // ---- MCP (EditCommands::subtitles, through TimelinePanel.subtitleCommand)
    // o = { do, trackId, ... } -> what is added to the result, or { error: { code, message } }
    function command(o) {
        function no(code, message) { return { error: { code: code, message: message } } }
        var fps = timeline.projectFps(), t = o.trackId ? track(o.trackId) : null, i
        if (o.trackId && !t) return no("not_found", "No subtitle track " + o.trackId + " (get_subtitles lists them).")
        if (o.do === "create") {
            if (!o.lines) {
                var r = create(o.name || "")
                return r.why ? no("invalid_argument", r.why.replace(" Timeline > Transcribe the Timeline's Clips makes them.", " The transcribe tool makes them."))
                             : { trackId: r.id, filesWithoutTranscript: without() }
            }
            var bad = checkLines(o.lines, fps)
            return bad !== "" ? no("invalid_argument", bad)
                 : { trackId: add(o.name || "", o.lines.map(function(l) { return { s: Plan.frame(l.start_s, fps), e: Plan.frame(l.end_s, fps), text: l.text.trim() } })) }
        }
        if (o.do === "delete") { removeTrack(t.id); return { trackId: t.id } }
        // edit: all of it is one step, or nothing is done
        if (t.locked && (o.set || o.remove || o.update)) return no("track_locked", "Subtitle track " + t.id + " is locked.")
        if (o.look && o.look.colour !== undefined && !/^#[0-9a-f]{6}$/i.test(o.look.colour)) return no("invalid_argument", "look.colour is written as #rrggbb.")
        var next = record(t), out = { trackId: t.id }
        if (o.update) {
            var u = Plan.update(made(), next.lines, next.gone, fps)
            next.lines = withIds(u.lines)
            out.correctedLinesLost = u.lost
            out.filesWithoutTranscript = without()
        }
        var remove = o.remove || []
        for (i = 0; i < remove.length; i++) {
            var x = next.lines.filter(function(l) { return l.id === remove[i] })[0]
            if (!x) return no("not_found", "No line " + remove[i] + " on " + t.id + ".")
            next.lines = next.lines.filter(function(l) { return l !== x })
            if (x.key && !next.lines.some(function(l) { return l.key === x.key }) && next.gone.indexOf(x.key) < 0) next.gone.push(x.key)
        }
        var set = o.set || []
        for (i = 0; i < set.length; i++) {
            var c = set[i], was = c.id ? next.lines.filter(function(l) { return l.id === c.id })[0] : null
            if (c.id && !was) return no("not_found", "No line " + c.id + " on " + t.id + ".")
            if (!was && (c.start_s === undefined || c.end_s === undefined || !c.text)) return no("invalid_argument", "A new line (without id) needs start_s, end_s and text.")
            if (c.text !== undefined && c.text.trim() === "") return no("invalid_argument", "An empty text: use `remove` to delete a line.")
            var s = c.start_s !== undefined ? Plan.frame(c.start_s, fps) : was.s, e = c.end_s !== undefined ? Plan.frame(c.end_s, fps) : was.e
            var n = was ? Object.assign({}, was, { s: s, e: e, ds: was.key ? was.ds + s - was.s : 0, de: was.key ? was.de + e - was.e : 0 }) : { s: s, e: e }
            if (c.text !== undefined && (!was || c.text.trim() !== was.text)) { n.text = c.text.trim(); n.edited = !!was }
            next.lines = next.lines.filter(function(l) { return l !== was }).concat([n])
        }
        next.lines = withIds(next.lines.sort(function(a, b) { return a.s - b.s }))
        var wrong = checkLines(next.lines.map(function(l) { return { start_s: l.s, end_s: l.e, text: l.text } }), fps)
        if (wrong !== "") return no("invalid_argument", wrong)
        if (o.name !== undefined) next.name = o.name
        if (o.look) next.look = Object.assign({}, next.look, o.look)
        if (o.visible !== undefined) next.hidden = !o.visible
        var all = records(tracks.map(function(y) { return y.id === t.id ? next : o.visible === true ? Object.assign({}, y, { hidden: true }) : y }))
        if (JSON.stringify(all) !== JSON.stringify(records())) step("Edit Subtitles", all)
        return out
    }
    function checkLines(lines, fps) {
        for (var i = 0; i < lines.length; i++) {
            var l = lines[i], p = lines[i - 1]
            if (Plan.frame(l.end_s, fps) - Plan.frame(l.start_s, fps) < 0.5 / fps) return "The line at " + l.start_s + " s has no length."
            if (l.text.trim() === "") return "The line at " + l.start_s + " s has no text."
            if (p && Plan.frame(l.start_s, fps) < Plan.frame(p.end_s, fps) - 1e-6)
                return "The line at " + l.start_s + " s begins before the one at " + p.start_s + " s ends (" + p.end_s + " s): lines are in order and never over each other."
        }
        return ""
    }
}
