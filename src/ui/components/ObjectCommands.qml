import QtQuick
import VideoEditor 1.0

// The AI tools of the recordings' objects (list_objects, add_object_point, track_object,
// change_object, set_object_mask, follow_object), for StudioCommands.qml: what the Objects tab of
// Logging, the Object Mask palette and "Follow object" of a title do. Times are those of the recording.
QtObject {
    id: root
    property var task: null             // ObjectTask
    property var workspace: null        // EditingWorkspace
    readonly property var store: task.store
    readonly property var bin: Backend.projectBinModel

    property var clicked: null          // {path, id, t} of the last add_object_point
    property var last: null             // {path, id, note, frames, error} of the last tracking

    function no(code, message) { return { error: { code: code, message: message } } }
    function refuse(why) {
        return no(/locked/.test(why) ? (/track/.test(why) ? "track_locked" : "conflict") : /already|still being|is being|are being/.test(why) ? "busy" : "invalid_argument", why)
    }
    function round(s) { return Math.round(s * 1000) / 1000 }
    function item(id) { return bin.fileItemsForCheck().find(function(f) { return f.itemId === id }) || null }
    function fpsOf(itemId) {
        var v = parseFloat(bin.data(bin.indexFromItemId(itemId), ProjectBinModel.FrameRateRole))
        var n = [24, 30, 48, 60, 120].find(function(x) { return Math.abs(v - x * 1000 / 1001) < 0.0105 })
        return n ? n * 1000 / 1001 : v > 0 ? v : 25
    }
    function secondsOf(itemId) {
        var p = String(bin.data(bin.indexFromItemId(itemId), ProjectBinModel.DurationRole) || "").split(":")
        return p.length === 3 ? Number(p[0]) * 3600 + Number(p[1]) * 60 + Number(p[2]) : 0
    }
    // {path, id, itemId, frame, seconds} of an object or an error
    function find(objectId) {
        var o = store.objects.find(function(x) { return x.id === objectId && x.part === undefined })
        if (!o) return no("not_found", "There is no object " + objectId + " (list_objects shows them).")
        var itemId = bin.itemIdForPath(o.media)
        return itemId ? { path: o.media, id: o.id, itemId: itemId, frame: 1 / fpsOf(itemId), seconds: secondsOf(itemId) } : no("not_found", "The recording of this object is not in the Project Bin.")
    }
    function picture(p, s) { return Math.max(0, Math.floor(s / p.frame + 0.05)) * p.frame + 0.0005 }

    function about(o) {
        var out = { objectId: o.id, name: o.name, colour: o.colour, itemId: bin.itemIdForPath(o.media), file: o.media.split("/").pop(), fine: o.fine,
                    points: o.points.map(function(p, i) { return { index: i, time_s: round(p.t), x: p.x, y: p.y, add: p.add } }),
                    tracked: store.ranges(o).map(function(r) { return { from_s: round(r.from), to_s: round(r.to) } }), usedBy: store.usersOf(o.id) }
        if (o.model) out.model = o.model
        if (task.rough(o.media, o.id).length) out.edgesMissing = true
        return out
    }
    function list(o) {
        return { objects: store.objects.filter(function(x) { return x.part === undefined && (!o.itemId || bin.itemIdForPath(x.media) === o.itemId) }).map(about) }
    }

    function point(o) {
        var p
        if (o.objectId) {
            p = find(o.objectId)
            if (p.error) return p
        } else {
            var f = o.itemId ? item(o.itemId) : null
            if (!f) return no("not_found", o.itemId ? "No file " + o.itemId + " in the Project Bin (list_bin_items shows them)." : "itemId (a new object) or objectId is needed.")
            if (bin.data(bin.indexFromItemId(o.itemId), ProjectBinModel.VideoRole) !== true) return no("invalid_argument", "This file has no picture.")
            p = { path: Speech.plainPath(f.path), id: "", itemId: o.itemId, frame: 1 / fpsOf(o.itemId), seconds: secondsOf(o.itemId) }
            if (o.remove !== undefined) return no("invalid_argument", "remove needs the objectId.")
        }
        if (p.seconds > 0 && o.time_s >= p.seconds) return no("invalid_argument", "time_s is after the end of the recording (" + p.seconds + " s).")
        task.frame = p.frame
        var made = p.id === "", t = picture(p, o.time_s || 0), why
        if (made) {
            p.id = store.add(p.path)
            if (o.name) store.change(p.path, p.id, { name: String(o.name).trim().slice(0, 80) || "Object" })
        }
        if (o.remove !== undefined) {
            var points = store.object(p.path, p.id).points
            if (!points[o.remove]) return no("not_found", "There is no point " + o.remove + ": the object has " + points.length + ".")
            t = points[o.remove].t
            why = task.removePoint(p.path, p.id, o.remove)
        } else why = task.addPoint(p.path, p.id, t, o.x, o.y, o.add !== false)
        if (why) {
            if (made) store.undo(p.path)
            return refuse(why)
        }
        clicked = { path: p.path, id: p.id, t: t }
        return { started: true }
    }
    function pointResult() {
        var c = clicked
        if (!c) return no("not_found", "Nothing was started.")
        if (task.busy(c.path, c.id, c.t)) return { working: true }
        clicked = null
        var o = store.object(c.path, c.id), s = task.shotAt(c.path, c.id, c.t)
        if (!o) return no("not_found", "The object was deleted meanwhile.")
        if (s && s.error) return no("engine_error", s.error)
        var out = about(o), found = ObjectMask.extent(task.nameAt(c.path, c.id, c.t))
        out.time_s = round(c.t)
        if (found.share !== undefined) out.found = found
        if (s && s.note) out.note = "It " + s.note
        return out
    }

    function track(o) {
        if (o.action === "stop") {
            if (!task.working) return no("conflict", "Nothing is running.")
            task.stop()
            return { started: true }
        }
        if (o.action === "status") return !task.working && !last ? no("not_found", "Nothing is running.") : { started: true }
        if (!o.objectId) return no("invalid_argument", "objectId is needed.")
        var p = find(o.objectId)
        if (p.error) return p
        task.frame = p.frame
        var x = store.object(p.path, p.id), from = o.from_s || 0, to = o.to_s !== undefined ? o.to_s : p.seconds > 0 ? p.seconds : 1e6
        if (!(to > from)) return no("invalid_argument", "to_s has to be after from_s.")
        // where it begins only matters among several clicks
        var t = o.time_s !== undefined ? o.time_s : x.points.length ? x.points[x.points.length - 1].t : from
        var why = o.action === "edges" ? task.refine(p.path, p.id) : task.start(p.path, p.id, from, to, t, o.direction || "both", o.action === "again")
        if (why) return refuse(why)
        last = { path: p.path, id: p.id }
        return { started: true }
    }
    function trackResult() {
        if (task.chain !== null || task.tracking) return { working: true, stage: "tracking", progress: MaskTracker.progress, left_s: Math.round(MaskTracker.secondsLeft) }
        if (task.refining) return { working: true, stage: "edges", progress: MaskEdges.progress, left_s: Math.round(MaskEdges.secondsLeft) }
        if (!last) return no("not_found", "Nothing was started.")
        var o = store.object(last.path, last.id), l = task.last
        if (!o) return no("not_found", "The object was deleted meanwhile.")
        if (l && l.path === last.path && l.id === last.id && l.broken) return no("engine_error", task.trackNote)
        var out = about(o), note = [task.trackNote, task.edgeNote].filter(function(n) { return n !== "" }).join(" ")
        if (l) out.frames = l.frames
        if (note) out.note = note
        return out
    }

    function change(o) {
        var p = find(o.objectId)
        if (p.error) return p
        if (task.busyWith(p.path, p.id)) return no("busy", "The object is being tracked: wait for that or stop it first.")
        if (o.delete) {
            var users = store.usersOf(p.id)
            if (users.length && !o.evenIfUsed) return no("conflict", "It is used: " + users.join(", ") + ". Take it off there first, or call again with evenIfUsed.", { reason: "in_use" })
            store.remove(p.path, p.id)
            return { objectId: p.id, deleted: true }
        }
        var why = ""
        if (o.colour !== undefined && !/^#[0-9a-f]{6}$/i.test(o.colour)) return no("invalid_argument", "colour: #rrggbb.")
        if (o.name !== undefined) store.rename(p.path, p.id, o.name)
        if (o.colour !== undefined) store.setColour(p.path, p.id, o.colour)
        if (o.fine !== undefined && o.fine !== store.object(p.path, p.id).fine)
            why = task.active(p.path, p.id) ? task.setFine(p.path, p.id, o.fine) : "Click the object first (add_object_point)."
        if (!why && o.fine) last = { path: p.path, id: p.id }
        return why ? refuse(why) : about(store.object(p.path, p.id))
    }

    // ---- what uses them, on the active timeline
    function mask(o) {
        var c = workspace.colourLayout, s = c.trackTask.store, tp = workspace.timelinePanel, m = c.trackTask.media(o.clipId)
        if (m.why) return no("invalid_argument", m.why.replace("cannot be tracked", "cannot have an object mask"))
        var n = s.gradeNode(o.clipId, o.nodeId)
        if (!n) return no("not_found", "The clip has no corrector or between node " + o.nodeId + " (get_clip shows its grade; set_clip_grade makes one).")
        s.flush()
        var was = s.objectMask(o.clipId, o.nodeId), now = Object.assign({ object: "", grow: 0, soft: 0, invert: false, fine: true }, was), any = o.clear === true
        ;["grow", "soft", "invert", "fine"].forEach(function(k) { if (o[k] !== undefined) { now[k] = o[k]; any = true } })
        if (o.objectId !== undefined) { now.object = o.objectId; any = true }
        var x = store.object(Speech.plainPath(m.path), now.object)
        if (any) {
            if (tp.isClipLocked(o.clipId)) return no("track_locked", "The clip is on a locked track.")
            if (n.locked) return no("conflict", "The node is locked.")
            if (o.clear) {
                if (!was) return no("invalid_argument", "The node has no object mask.")
            } else if (!x) return no("not_found", now.object ? "This clip's recording has no object " + now.object + " (list_objects with its itemId)." : "objectId is needed: the node has no object mask yet.")
            s.stage(o.clipId, o.nodeId, { objectMask: o.clear ? null : { object: now.object, grow: now.grow, soft: now.soft, invert: now.invert, fine: now.fine } }, o.clear ? "Remove object mask" : was ? "Adjust object mask" : "Object mask", true)
        }
        var out = { clipId: o.clipId, nodeId: o.nodeId, changed: any }
        if (o.clear || !was && !any) return Object.assign(out, { objectId: "" })
        function tl(t) { return round(m.start + (t - m.from) / m.speed) }
        return Object.assign(out, { objectId: now.object, name: x ? x.name : "", grow: now.grow, soft: now.soft, invert: now.invert, fine: now.fine,
                                    masked: x ? store.ranges(x).filter(function(r) { return r.to > m.from && r.from < m.to }).map(function(r) { return { from_s: tl(Math.max(m.from, r.from)), to_s: tl(Math.min(m.to, r.to)) } }) : [] })
    }
    function follow(o) {
        var tp = workspace.timelinePanel, f = workspace.titleFollow, c = tp.clipsArray().find(function(x) { return x.clipId === o.clipId })
        if (!c) return no("not_found", "No clip " + o.clipId + ".")
        if (c.clipKind !== "title") return no("invalid_argument", "Only a title can follow an object.")
        if (tp.isClipLocked(o.clipId)) return no("track_locked", "The title is on a locked track.")
        var r = f.command(o)
        return r.why ? refuse(r.why) : Object.assign({ clipId: o.clipId, changed: true }, r)
    }
}
