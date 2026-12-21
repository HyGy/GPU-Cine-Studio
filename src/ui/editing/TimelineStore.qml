import QtQuick
import VideoEditor 1.0

// TimelineStore: a project's multiple timelines (id -> {id, name, settings,
// view, state}). One instance lives in EditingWorkspace.qml. The store holds
// the AUTHORITATIVE data for every timeline; the live TimelinePanel only ever
// shows the ACTIVE one (loaded via EditingWorkspace.loadProjectJSON, exactly
// like a single-timeline project today).
//
// `items` is an ES6 Map (NOT a plain object): Qt 6.4.2 QML segfaults on
// `delete obj[key]` + reinsertion, so dictionary-shaped data must be a Map.
// `order` is the display order (array of ids). `activeId` points into both.
// `revision` increments on every change a QML binding needs to follow (order,
// names, active) - QML bindings read it to re-evaluate (a Map is not itself
// a bindable dependency).
QtObject {
    id: store
    objectName: "timelineStore"

    // The EditingWorkspace that owns this store (provides getProjectJSON /
    // loadProjectJSON / timelinePanel / timelineEngine).
    property var workspace: null

    property var items: new Map()          // id -> {id, name, settings, view, state}
    property var order: []                 // ids in display order
    property string activeId: ""
    property int nextId: 1
    property int revision: 0
    // True while a timeline's state is being loaded into the panel (the
    // window between init/switch and loadProjectJSON). captureActive() must
    // NOT run then: the panel still shows the PREVIOUS timeline (or nothing),
    // so it would overwrite the freshly loaded/initialized state with the
    // wrong clips (revision++ re-evaluates the manager-dialog list binding,
    // which calls captureActive() synchronously).
    property bool suppressCapture: false

    // View state applied after the active timeline's `state` has finished
    // loading (playhead seek + zoom/scroll/track height).
    property var pendingView: null

    function timelinePanel() { return workspace ? workspace.timelinePanel : null }
    function timelineEngine() { return workspace ? workspace.timelineEngine : null }

    // The default view for a brand-new timeline. `pps` mirrors TimelinePanel's
    // initial pixelsPerSecond (50); trackHeight 121 is the app default.
    function defaultView() {
        return { playhead_s: 0, pps: 50, contentX: 0, contentY: 0, trackHeight: 121 }
    }

    // The default timeline settings (the project profile; "auto" stays "auto").
    function defaultSettings() {
        return {
            width: Backend.getSetting("project/width", "auto"),
            height: Backend.getSetting("project/height", "auto"),
            fps: Backend.getSetting("project/fps", "auto")
        }
    }

    // The default tracks a brand-new project has (TimelinePanel.tracksModel's
    // ListElement defaults: V2, V1, A1, A2). Matches what EditingWorkspace.
    // getProjectJSON() serializes for an empty timeline.
    function defaultTracks() {
        var mk = function(trackId, type) {
            return { trackId: trackId, type: type, name: "", disabled: false, hidden: false,
                     muted: false, volume: 1.0, solo: false, pan: 0.0, locked: false }
        }
        return [ mk("V2", "video"), mk("V1", "video"), mk("A1", "audio"), mk("A2", "audio") ]
    }

    // The "new project" empty state - exactly the shape EditingWorkspace.
    // getProjectJSON() produces (so loadProjectJSON() loads it unchanged).
    function emptyState() {
        return {
            tracks: defaultTracks(),
            clips: [],
            pixelsPerSecond: 50,
            totalSeconds: 120,
            masterVolume: 1.0,
            rippleAllTracks: false
        }
    }

    // Allocates the next timeline id and the default "Timeline N" name for it.
    function allocTimeline() {
        var n = nextId
        nextId++
        return { id: "tl" + n, n: n }
    }

    // --- init ----------------------------------------------------------------

    // Fill the store from a parsed `timelines` object. Returns false (and
    // leaves the store empty) when the object has no items.
    function initFromProject(tl) {
        suppressCapture = true
        items = new Map()
        order = []
        activeId = ""
        nextId = 1
        if (!tl || !tl.items || tl.items.length === 0) {
            revision++
            return false
        }
        for (var i = 0; i < tl.items.length; i++) {
            var it = tl.items[i]
            var id = it && it.id ? String(it.id) : ""
            if (id === "" || items.has(id)) continue
            items.set(id, {
                id: id,
                name: (it.name && String(it.name).trim() !== "") ? String(it.name) : ("Timeline " + (order.length + 1)),
                comment: (typeof it.comment === "string") ? it.comment : "",
                settings: (it.settings && typeof it.settings === "object") ? it.settings : defaultSettings(),
                view: (it.view && typeof it.view === "object") ? it.view : defaultView(),
                state: (it.state && typeof it.state === "object") ? it.state : emptyState()
            })
            order.push(id)
            var m = /^tl(\d+)$/.exec(id)
            if (m) nextId = Math.max(nextId, parseInt(m[1]) + 1)
        }
        if (tl.nextId && typeof tl.nextId === "number" && tl.nextId > nextId) nextId = tl.nextId
        activeId = (tl.active && items.has(String(tl.active))) ? String(tl.active) : order[0]
        revision++
        return order.length > 0
    }

    // One timeline ("Timeline 1") from a single editing state (the Kdenlive
    // importer / a wrapped single-timeline project).
    function initSingle(state, settings) {
        suppressCapture = true
        items = new Map()
        order = []
        nextId = 2
        var id = "tl1"
        items.set(id, {
            id: id,
            name: "Timeline 1",
            settings: (settings && typeof settings === "object") ? settings : defaultSettings(),
            view: defaultView(),
            state: (state && typeof state === "object") ? state : emptyState()
        })
        order = [id]
        activeId = id
        revision++
    }

    // --- capture / serialize ------------------------------------------------

    // The active entry WITHOUT capturing the live timeline (used right after
    // initFromProject(), before the active state has been loaded into the
    // panel - captureActive() would overwrite it with the empty panel state).
    function activeItem() {
        return items.has(activeId) ? items.get(activeId) : null
    }

    // Saves the live active timeline's state + view into its store entry.
    function captureActive() {
        if (suppressCapture || activeId === "" || !items.has(activeId)) return
        var it = items.get(activeId)
        var state = emptyState()
        if (workspace && workspace.getProjectJSON) {
            try { state = JSON.parse(workspace.getProjectJSON()) } catch (e) {}
        }
        var p = timelinePanel()
        var e = timelineEngine()
        var view = {
            playhead_s: e ? (e.position / 1000.0) : 0,
            pps: p ? p.pixelsPerSecond : 50,
            contentX: (p && p.tracksFlickable) ? p.tracksFlickable.contentX : 0,
            contentY: (p && p.tracksFlickable) ? p.tracksFlickable.contentY : 0,
            trackHeight: p ? p.trackHeight : 121
        }
        it.state = state
        it.view = view
        items.set(activeId, it)
    }

    // The whole `timelines` object, in display order (the active entry stays
    // where it is; `active` only references it).
    function getTimelinesJSONObject() {
        captureActive()
        var arr = []
        for (var i = 0; i < order.length; i++) {
            var it = items.get(order[i])
            arr.push({ id: it.id, name: it.name, comment: it.comment || "", settings: it.settings, view: it.view, state: it.state })
        }
        return { count: order.length, active: activeId, nextId: nextId, items: arr }
    }

    // --- view restore --------------------------------------------------------

    function applyView(view) {
        if (!view) return
        var p = timelinePanel()
        var e = timelineEngine()
        if (p) {
            if (typeof view.pps === "number" && view.pps > 0) p.pixelsPerSecond = view.pps
            if (p.setTrackHeight && typeof view.trackHeight === "number") p.setTrackHeight(view.trackHeight)
            var f = p.tracksFlickable
            if (f) {
                f.contentX = (typeof view.contentX === "number") ? view.contentX : 0
                f.contentY = (typeof view.contentY === "number") ? view.contentY : 0
            }
        }
        if (e) e.seek(Math.round((view.playhead_s || 0) * 1000))
    }

    // --- switch --------------------------------------------------------------

    // Edits staged but not yet written (the Colour tab writes a palette drag
    // 450 ms after it stops) must land on THIS timeline's clip before it is
    // captured / unloaded: the same hook undo / redo uses.
    function flushPending() {
        var p = timelinePanel()
        if (p && p.aboutToUndoRedo) p.aboutToUndoRedo()
    }

    function busy() {
        var p = timelinePanel()
        if (!p) return false
        return (p.activeDragItem !== null && p.activeDragItem !== undefined)
            || (p.trimActiveClipId !== undefined && p.trimActiveClipId !== "")
            || (p.undoDepth !== undefined && p.undoDepth > 0)
    }

    function switchTo(id, dlg) {
        if (id === activeId) return { ok: true }
        if (!items.has(id))
            return { ok: false, code: "not_found", message: "unknown timelineId " + id + " (known: " + order.join(", ") + ")" }
        if (busy())
            return { ok: false, code: "busy", message: "the timeline is busy (a drag/trim/edit is in progress)" }

        var e = timelineEngine()
        if (e && e.playing) e.pause()

        flushPending()
        captureActive()
        var it = items.get(id)
        // Read the target's view NOW: after loadProjectJSON (below) a
        // binding-triggered captureActive can overwrite it with the
        // not-yet-restored panel state, so keep a reference here.
        pendingView = it.view
        suppressCapture = true
        activeId = id
        revision++

        if (dlg) {
            dlg.reset()
            dlg.open()
            dlg.setStep("Switching timeline...")
        }
        if (workspace && workspace.loadProjectJSON) {
            workspace.loadProjectJSON(JSON.stringify(it.state), dlg || null)
        }

        // suppressCapture stays true until restorePendingView() has applied
        // the saved view (playhead/zoom/scroll), so no capture reads the
        // panel before its view is restored.
        Qt.callLater(restorePendingView)
        return { ok: true, id: id, name: it.name }
    }

    function restorePendingView() {
        var v = pendingView
        pendingView = null
        applyView(v)
        suppressCapture = false
    }

    // --- create / duplicate / rename / remove -------------------------------

    function create(name, duplicateOf) {
        if (duplicateOf !== undefined && duplicateOf !== null && duplicateOf !== "")
            return duplicate(duplicateOf, name)
        if (busy())
            return { ok: false, code: "busy", message: "the timeline is busy (a drag/trim/edit is in progress)" }
        flushPending()
        captureActive()
        var alloc = allocTimeline()
        var nm = (name !== undefined && name !== null && String(name).trim() !== "") ? String(name).trim() : ("Timeline " + alloc.n)
        items.set(alloc.id, { id: alloc.id, name: nm, settings: defaultSettings(), view: defaultView(), state: emptyState() })
        order.push(alloc.id)
        revision++
        return switchTo(alloc.id, null)
    }

    function duplicate(id, name) {
        if (!items.has(id))
            return { ok: false, code: "not_found", message: "unknown timelineId " + id + " (known: " + order.join(", ") + ")" }
        if (id === activeId) { flushPending(); captureActive() }
        var src = items.get(id)
        var newState = remapClipIds(src.state)

        var alloc = allocTimeline()
        var nm = (name !== undefined && name !== null && String(name).trim() !== "") ? String(name).trim() : ("Timeline " + alloc.n)
        items.set(alloc.id, {
            id: alloc.id,
            name: nm,
            settings: JSON.parse(JSON.stringify(src.settings || defaultSettings())),
            view: defaultView(),
            state: newState
        })
        order.push(alloc.id)
        revision++
        return switchTo(alloc.id, null)
    }

    // Deep-copies a timeline state and gives every clip a FRESH id, remapping
    // every clip-id reference. Required rewrites (everything in the clip JSON
    // that can point at another clip): clipId, linkedClipId, linkGroupId (one
    // new value per link group), transitionOriginalBId. Everything else
    // (effects/grade, sourceItemId, waveformPath, ...) is copied verbatim.
    function remapClipIds(state) {
        var clips = (state && state.clips) ? state.clips : []
        var idMap = new Map()      // old clipId -> new clipId
        var groupMap = new Map()   // old linkGroupId -> new linkGroupId
        var t0 = Date.now()
        var counter = 0
        for (var i = 0; i < clips.length; i++) {
            var oldId = clips[i].clipId
            if (oldId === undefined || oldId === null || oldId === "") continue
            idMap.set(String(oldId), "clip_" + t0 + "_" + (counter++))
        }
        var newClips = []
        for (var j = 0; j < clips.length; j++) {
            var c = clips[j]
            var nc = JSON.parse(JSON.stringify(c))
            var oldId = c.clipId
            if (idMap.has(String(oldId))) nc.clipId = idMap.get(String(oldId))
            if (c.linkedClipId && idMap.has(String(c.linkedClipId))) nc.linkedClipId = idMap.get(String(c.linkedClipId))
            else nc.linkedClipId = ""
            if (c.linkGroupId) {
                if (!groupMap.has(String(c.linkGroupId))) groupMap.set(String(c.linkGroupId), "grp_" + t0 + "_" + groupMap.size)
                nc.linkGroupId = groupMap.get(String(c.linkGroupId))
            }
            if (c.transitionOriginalBId && idMap.has(String(c.transitionOriginalBId)))
                nc.transitionOriginalBId = idMap.get(String(c.transitionOriginalBId))
            else nc.transitionOriginalBId = ""
            newClips.push(nc)
        }
        var out = JSON.parse(JSON.stringify(state))
        out.clips = newClips
        return out
    }

    function rename(id, name) {
        if (!items.has(id))
            return { ok: false, code: "not_found", message: "unknown timelineId " + id + " (known: " + order.join(", ") + ")" }
        var nm = (name !== undefined && name !== null) ? String(name).trim() : ""
        if (nm === "")
            return { ok: false, code: "invalid_argument", message: "name must not be empty" }
        var it = items.get(id)
        it.name = nm
        items.set(id, it)
        revision++
        return { ok: true, id: id, name: nm }
    }

    function remove(id) {
        if (!items.has(id))
            return { ok: false, code: "not_found", message: "unknown timelineId " + id + " (known: " + order.join(", ") + ")" }
        if (order.length <= 1)
            return { ok: false, code: "invalid_argument", message: "cannot delete the last timeline" }
        var idx = order.indexOf(id)
        if (id === activeId) {
            var neighbor = (idx + 1 < order.length) ? order[idx + 1] : order[idx - 1]
            var sw = switchTo(neighbor, null)
            if (!sw.ok) return sw
        }
        items.delete(id)
        order.splice(order.indexOf(id), 1)
        revision++
        return { ok: true, id: id }
    }

    // --- UI helpers ----------------------------------------------------------

    // [{id, name, active, clipCount, settings}] in display order, for the
    // manager dialog and list_timelines. Captures the active timeline first
    // so clipCount is current.
    function listItems() {
        captureActive()
        revision
        var out = []
        for (var i = 0; i < order.length; i++) {
            var id = order[i]
            var it = items.get(id)
            out.push({
                id: id,
                name: it.name,
                active: id === activeId,
                clipCount: (it.state && it.state.clips) ? it.state.clips.length : 0,
                settings: it.settings || {}
            })
        }
        return out
    }

    // Same shape as listItems() but WITHOUT captureActive() - a pure read for
    // bindings (the manager dialog's list), so the binding does not re-trigger
    // itself through the capture's panel reads (QML "Binding loop" warning).
    function peekItems() {
        revision
        var out = []
        for (var i = 0; i < order.length; i++) {
            var id = order[i]
            var it = items.get(id)
            out.push({
                id: id,
                name: it.name,
                active: id === activeId,
                clipCount: (it.state && it.state.clips) ? it.state.clips.length : 0,
                settings: it.settings || {}
            })
        }
        return out
    }

    // The combo model: [{id, label}]; duplicate names get " (2)", " (3)", ...
    // The revision read keeps callers' bindings live.
    function comboModel() {
        revision
        var out = []
        var seen = new Map()
        for (var i = 0; i < order.length; i++) {
            var id = order[i]
            var it = items.get(id)
            if (!it) continue          // mid re-init (items replaced before order)
            var nm = it.name || id
            var c = seen.get(nm) || 0
            seen.set(nm, c + 1)
            out.push({ id: id, label: c === 0 ? nm : (nm + " (" + (c + 1) + ")") })
        }
        return out
    }

    function comboIndexFor(id) {
        revision
        return order.indexOf(id)
    }

    function activeName() {
        revision
        return items.has(activeId) ? items.get(activeId).name : ""
    }

    // The active timeline's clip count (current, for the manager dialog).
    function activeClipCount() {
        captureActive()
        var it = items.get(activeId)
        return (it && it.state && it.state.clips) ? it.state.clips.length : 0
    }

    // --- MCP JSON wrappers ----------------------------------------------------

    function listTimelinesJson() {
        return JSON.stringify({ ok: true, timelines: listItems() })
    }

    function switchTimelineJson(id) {
        return JSON.stringify(switchTo(id, null))
    }

    function createTimelineJson(name, duplicateOf) {
        return JSON.stringify(create(name, duplicateOf))
    }

    function renameTimelineJson(id, name) {
        return JSON.stringify(rename(id, name))
    }

    function deleteTimelineJson(id) {
        return JSON.stringify(remove(id))
    }
}
