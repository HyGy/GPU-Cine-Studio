import QtQuick
import VideoEditor 1.0

// The objects of the recordings (the Objects tab of Logging), by file: saved at every change in
// masks/objects.json of the project's folder, not with the project (what was tracked for minutes is
// not lost with "Don't save"), with an Undo of their own that has nothing to do with the timeline's.
// object = { id, name, colour, media (path of the file),
//   points, layers, fine, model: as in a node's object mask (MaskTask.qml), times are the media's,
//   end: where the pictures of the file end, once a tracking has got there (0 = not known) }
//   part: not one of the user's objects, but a correction of the Stabilisation tab: what was clicked
//   belongs to this part of the picture (PictureParts.h). No name, colour or Undo; the later one counts.
// A finished part is never made again: a later one is one more layer.
QtObject {
    id: store
    property int revision: 0
    onRevisionChanged: { ObjectLinks.setObjects(objects); save() }      // (the engines take them from there)
    property var objects: []                // of all files
    property var steps: new Map()           // file -> [{label, list (its objects before), token}]
    readonly property var colours: ["#28c8ff", "#ff9f40", "#6fdc6f", "#ff6fae", "#c79bff", "#ffe14d", "#ff6a5e", "#4fe0c0"]
    // Which clips use an object: function(id) -> [text]
    property var usersOf: function(id) { return [] }

    function of(file) { revision; return file === "" ? [] : objects.filter(function(o) { return o.media === file && o.part === undefined }) }
    function partsOf(file) { revision; return file === "" ? [] : objects.filter(function(o) { return o.media === file && o.part !== undefined }) }
    function object(file, id) { revision; return objects.find(function(o) { return o.id === id && o.media === file }) || null }

    // ---- the file
    property string problem: ""             // why they could not be read or saved
    property var pending: null              // {media, id, file}: a tracking that runs, and where its masks go
    onPendingChanged: save()
    function save() { problem = ObjectMask.saveObjects(JSON.stringify(objects), pending ? JSON.stringify(pending) : "") || opened }
    property string opened: ""              // what was wrong when the project was opened
    // inProject: the section "objects" of a project file of before
    function openProject(dir, inProject) {
        var r = ObjectMask.openProject(dir, JSON.stringify(inProject || []))
        opened = r.problem
        open(JSON.parse(r.objects))
    }
    // These instead of what there is.
    function open(list) {
        objects = (Array.isArray(list) ? list : []).filter(function(o) { return !!o && typeof o.id === "string" && o.id !== "" && typeof o.media === "string" }).map(function(o) {
            return Object.assign({}, o, { name: String(o.name || "Object"), colour: /^#[0-9a-f]{6}$/i.test(o.colour) ? o.colour : colours[0],
                                          points: Array.isArray(o.points) ? o.points : [], layers: Array.isArray(o.layers) ? o.layers : [], fine: o.fine === true, end: Number(o.end) || 0 })
        })
        steps = new Map()
        revision++
        pending = null                      // (after them: what a broken off tracking left is among them now)
    }
    // The names of the mask files that are in use are in it
    function usedText() { return JSON.stringify(objects) }
    // Missing media were found again: Map old path -> new path
    function relink(moved) {
        var to = new Map()
        moved.forEach(function(v, k) { to.set(Speech.plainPath(k), Speech.plainPath(v)) })
        objects = objects.map(function(o) { return to.has(o.media) ? Object.assign({}, o, { media: to.get(o.media) }) : o })
        to.forEach(function(v, k) { if (steps.has(k)) { steps.set(v, steps.get(k)); steps.set(k, []) } })
        revision++
    }

    // ---- Undo. Steps with the same token (several parts of one tracking) are one.
    function remember(file, label, token) {
        opened = ""
        var l = steps.get(file) || [], top = l[l.length - 1]
        if (token && top && top.token === token) return
        l.push({ label: label, list: of(file), token: token || "" })
        if (l.length > 100) l.shift()
        steps.set(file, l)
    }
    function undoLabel(file) { revision; var l = steps.get(file) || []; return l.length ? l[l.length - 1].label : "" }
    function undo(file) {
        var l = steps.get(file) || []
        if (!l.length) return
        var was = l.pop().list.map(function(o) { return Object.assign({}, o, { media: file }) })
        objects = objects.filter(function(o) { return o.media !== file || o.part !== undefined }).concat(was)
        revision++
    }

    // ---- changes. (An object is never changed in place: the steps have the old ones.)
    function change(file, id, what) {
        objects = objects.map(function(o) { return o.id === id && o.media === file ? Object.assign({}, o, what) : o })
        revision++
    }
    function add(file) {
        var l = of(file), n = 1
        while (l.some(function(o) { return o.name === "Object " + n })) n++
        remember(file, "New Object")
        var o = { id: "o" + Date.now().toString(36) + Math.floor(Math.random() * 1e6).toString(36), name: "Object " + n, media: file,
                  colour: colours.find(function(c) { return !l.some(function(x) { return x.colour === c }) }) || colours[l.length % colours.length],
                  points: [], layers: [], fine: false, model: "", end: 0 }
        objects = objects.concat([o])
        revision++
        return o.id
    }
    function addPart(file, part) {
        var o = { id: "p" + Date.now().toString(36) + Math.floor(Math.random() * 1e6).toString(36), name: "Part", media: file, colour: colours[0], part: part, points: [], layers: [], fine: false, model: "", end: 0 }
        objects = objects.concat([o])
        revision++
        return o.id
    }
    function removePart(file, id) {
        objects = objects.filter(function(o) { return o.id !== id || o.media !== file })
        revision++
    }
    // An object of a tracked mask that belongs to none (a row of ObjectMask.lost())
    function bringBack(file, row) {
        var id = add(file)
        change(file, id, { layers: [{ file: row.file }] })
        steps.get(file)[steps.get(file).length - 1].label = "Bring Back"
        revision++
        return id
    }
    function remove(file, id) {
        if (!object(file, id)) return
        remember(file, "Delete Object")
        objects = objects.filter(function(o) { return o.id !== id || o.media !== file })
        revision++
    }
    function rename(file, id, name) {
        name = name.replace(/\s+/g, " ").trim().slice(0, 80)
        var o = object(file, id)
        if (!o || name === "" || name === o.name) return
        remember(file, "Rename Object")
        change(file, id, { name: name })
    }
    function setColour(file, id, colour) {
        var o = object(file, id)
        if (!o || o.colour === colour) return
        remember(file, "Object Colour")
        change(file, id, { colour: colour })
    }

    // ---- what is tracked
    function tracks(o) { return o ? o.layers.filter(function(l) { return l.t === undefined }).map(function(l) { return l.file }) : [] }
    function ranges(o) { var t = tracks(o); return t.length ? ObjectMask.ranges(t) : [] }       // [{from, to}] in order
    // The parts of from..to that have no mask. frame: the length of a picture; shorter ones do not count
    function missing(o, from, to, frame) {
        var out = [], at = from, end = o && o.end > 0 ? Math.min(to, o.end) : to
        ranges(o).forEach(function(r) {
            out.push({ from: at, to: Math.min(r.from, end) })
            at = Math.max(at, r.to)
        })
        out.push({ from: at, to: end })
        return out.filter(function(g) { return g.to - g.from > frame * 0.6 })
    }

    // ---- the grade's part in MaskTask.qml (clip = the file, node = the object)
    property string joined: ""              // the token of the tracking that is running
    readonly property QtObject refresher: QtObject { function request() {} }
    function gradeNode(file, id) { return object(file, id) }
    function objectMask(file, id) { return object(file, id) }
    readonly property var labels: ({ "Track object mask": "Tracking", "Add mask point": "Click", "Add mask point (take away)": "Click", "Remove mask point": "Delete Point", "Object mask with another model": "Another Model",
                                     "Fine mask edges": "Fine Edges", "Fine mask edges off": "Fine Edges Off" })
    function stage(file, id, change, label, done) {
        var m = change.objectMask
        if (object(file, id).part === undefined) remember(file, labels[label] || label, joined)
        store.change(file, id, m ? { points: m.points, layers: m.layers, fine: m.fine === true, model: m.model || "" } : { points: [], layers: [] })
    }
}
