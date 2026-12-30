import QtQuick
import VideoEditor 1.0
import "NestedTimelines.js" as Nested
import "PushPlanner.js" as Planner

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
    // True while switchTo() loads the target: EditingWorkspace.resetTimeline()
    // must keep the undo histories then (any other reset clears them all).
    property bool switching: false

    // View state applied after the active timeline's `state` has finished
    // loading (playhead seek + zoom/scroll/track height).
    property var pendingView: null

    // Emitted after a switch has started loading the new active timeline
    // (its profile is already live in project/*). main.qml refreshes the
    // Render tab's resolution / frame-rate defaults from it.
    signal switched(string id)
    // The ACTIVE timeline's profile changed in place (MCP set_timeline_settings):
    // the Render tab's resolution / frame-rate defaults follow it like on a switch.
    signal activeProfileChanged()

    function timelinePanel() { return workspace ? workspace.timelinePanel : null }
    function timelineEngine() { return workspace ? workspace.timelineEngine : null }

    // ---- per-timeline undo history (UndoStack.h) ---------------------------
    // The live stacks are the active timeline's, the others wait in the same
    // object under their id. Not part of the project file, see saveHistories().
    function undoHistory() {
        var p = timelinePanel()
        return (p && p.undoHistory) ? p.undoHistory : null
    }
    // Other data comes into the store: ids repeat between projects.
    function clearAllHistories() {
        undoneImports = new Map()
        var h = undoHistory()
        if (h) h.clearAll()
    }
    // ---- keeping the histories after exit (Settings > Editing) ----
    // One file per timeline in the project's cache: history/saved goes with
    // the project file, history/autosave with its recovery copy.
    function keepHistory() { return String(Backend.getSetting("history/keepAfterExit", true)) === "true" }
    function historyFile(variant, id) { return Backend.cacheManager.historyDir() + "/" + variant + "/" + id + ".json" }
    function saveHistories(variant) {
        var h = undoHistory(), dir = Backend.cacheManager.historyDir()
        if (!h || dir === "") return
        Backend.cacheManager.clearHistoryFiles(variant)      // deleted timelines, histories without steps
        if (!keepHistory()) return
        for (var i = 0; i < order.length; i++) {
            var id = order[i], live = id === activeId
            if (!/^[A-Za-z0-9_-]+$/.test(id)) continue           // from the project file: never a path
            h.saveFile(historyFile(variant, id), live ? "" : id,
                       live ? timelinePanel().serializeTimelineState() : snapshotOfState(items.get(id).state))
        }
    }
    // After a project was loaded (the active timeline is in the panel).
    // Returns the names of the timelines whose kept history was refused: it
    // was written for another state than the one in the project file.
    function loadHistories(variant) {
        var h = undoHistory(), refused = []
        if (!h || !keepHistory() || Backend.cacheManager.historyDir() === "") return refused
        for (var i = 0; i < order.length; i++) {
            var id = order[i], live = id === activeId
            if (!/^[A-Za-z0-9_-]+$/.test(id)) continue           // from the project file: never a path
            var file = historyFile(variant, id)
            if (!h.loadFile(file, live ? "" : id,
                            live ? timelinePanel().serializeTimelineState() : snapshotOfState(items.get(id).state))
                    && Backend.fileExists(file))
                refused.push(items.get(id).name)
        }
        return refused
    }

    // ---- timelines as clips of other timelines (NestedTimelines.js) ----------
    // The inner clips of a "timeline" clip on timeline `outerId` (default: the
    // active one) as the engine takes them. An inner timeline is never the
    // active one, so the stored states are current.
    // A clip's effects for the engine: that of a timeline has the grade of the inner one in front.
    function engineEffects(c) { return Nested.isNested(c) ? Nested.engineEffects(items, c) : c.effects || "" }
    // An entry of an engine's list with what it needs besides (a title that follows an object: the clips under it).
    function engineClip(c, entry, stored) {
        return c.clipKind === "title" && String(c.effects || "").indexOf('"follow"') >= 0 ? Object.assign(entry, Nested.under(c, stored || timelinePanel().clipsArray())) : entry
    }
    // The grade of a timeline as JSON, "" = none.
    function timelineGradeJson(id) {
        var g = !id || id === activeId ? timelinePanel().timelineGrade : Nested.gradeOf(items.get(id))
        return g ? JSON.stringify(g) : ""
    }
    function nestedClipsOf(ref, outerId) { return Nested.engineClips(items, ref, [outerId || activeId]) }
    // Its source files that are not on disk, of the part [from, to) in seconds.
    function nestedMissing(ref, from, to) {
        revision
        var mav = Backend.mediaAvailability
        if (mav.missingCount === 0) return []
        var gone = new Set(mav.missing.map(function(m) { return m.path }))
        return Nested.mediaPaths(nestedClipsOf(ref), from, to).map(function(p) { return mav.localPath(p) }).filter(function(p) { return gone.has(p) })
    }
    // An inner timeline may have got longer or shorter since this one was last
    // open: its clips follow, what is behind them by the Push setting, as one
    // undo step here (PushPlanner.followLengths()). Inner ones first. Only for
    // stored timelines; run when one is opened, rendered or read.
    // Returns the texts for the user.
    // live: also for the open one (followLinked()).
    function followNested(id, above, live) {
        var told = [], path = (above || []).concat([id])
        if ((id === activeId && !live) || !items.has(id)) return told
        var it = items.get(id)
        Nested.innerIds(it).forEach(function(x) {
            if (path.indexOf(x) < 0) followNested(x, path).forEach(function(t) { if (told.indexOf(t) < 0) told.push(t) })
        })
        var p = timelinePanel(), clips = Nested.clipsOf(it)
        if (!p || !clips.some(Nested.isNested)) return told
        var locked = (it.state.tracks || []).filter(function(t) { return t.locked }).map(function(t) { return t.trackId })
        var r = Planner.followLengths(clips, function(ref) { return items.has(ref) ? Nested.lengthOf(items.get(ref)) : -1 }, locked,
                                      p.activePushMode, Nested.rateOf(normalizeSettings(it.settings).fps))
        function names(ids) {
            var out = []
            clips.forEach(function(c) {
                var n = ids.has(c.clipId) && Nested.isNested(c) ? "\"" + items.get(c.timelineRef).name + "\"" : ""
                if (n !== "" && out.indexOf(n) < 0) out.push(n)
            })
            return out.join(", ")
        }
        r.refused.forEach(function(x) {
            var t = names(new Map([[x.clipId, 1]])) + " in \"" + it.name + "\" could not follow its new length: " + x.reason + "."
            if (told.indexOf(t) < 0) told.push(t)
        })
        if (r.lengths.size === 0) return told
        // the known inner length is no edit: an undo leaves it as it is now
        var measured = clips.map(function(c) {
            if (!r.lengths.has(c.clipId)) return c
            var o = Object.assign({}, c, { nestedLength: r.lengths.get(c.clipId) })
            if (r.cuts.has(c.clipId)) o.nestedCut = r.cuts.get(c.clipId)
            return o
        })
        it.state = Object.assign({}, it.state, { clips: measured })
        if (r.changes.size === 0) {
            if (live) p.restoreTimelineState(snapshotOfState(it.state), "")
            return told
        }
        var before = snapshotOfState(it.state)
        it.state = Object.assign({}, it.state, { clips: measured.map(function(c) {
            var ch = r.changes.get(c.clipId)
            if (!ch) return c
            var o = Object.assign({}, c, { startTime: ch.start, durationSeconds: ch.duration })
            if (Nested.isNested(c)) o.nestedCut = ch.cut
            // the cut of a transition goes with the clip's end
            if (c.hasTransition && c.transitionOriginalStartB)
                o.transitionOriginalStartB = c.transitionOriginalStartB + ch.start + ch.duration - c.startTime - c.durationSeconds
            return o
        }) })
        if (it.linked) return []            // another project's: as it will look there
        var h = undoHistory(), after = snapshotOfState(it.state)
        if (live) p.restoreTimelineState(after, "")
        if (h) h.pushSettingsStep(live ? "" : id, before, after, "", "", "Timeline clip follows its new length")
        told.push(names(r.changes) + " changed length: its clips in \"" + it.name + "\" follow.")
        return told
    }
    // May `innerId` be put into `outerId`? {ok, reason, takeCanvas}
    function nestingCheck(outerId, innerId) {
        captureActive()
        return Nested.check(items, outerId, innerId)
    }
    // What placing timeline `innerId` on the active one needs: {ok, reason,
    // takeCanvas, clip: the placeBinClip() / clip row values}.
    function nestedPlacement(innerId) {
        var r = nestingCheck(activeId, innerId)
        if (!r.ok) return r
        var it = items.get(innerId), len = Nested.lengthOf(it)
        r.clip = { clipKind: "timeline", timelineRef: innerId, nestedLength: len, itemName: it.name, itemPath: "",
                   sourceItemId: "", durationSeconds: len, sourceOffset: 0,
                   hasVideo: Nested.hasPicture(it), hasAudio: Nested.hasSound(it) }
        return r
    }
    // The same for add_clip {timelineId}: the clip values, or an error.
    function nestedPlacementJson(innerId) {
        if (!items.has(innerId))
            return JSON.stringify({ ok: false, code: "not_found", message: "unknown timelineId " + innerId + " (known: " + order.join(", ") + ")" })
        followNested(innerId)
        var r = nestedPlacement(innerId)
        if (!r.ok) return JSON.stringify({ ok: false, code: "invalid_argument", message: r.reason })
        // it would change the frame rate the given times are counted in
        if (r.takeCanvas)
            return JSON.stringify({ ok: false, code: "invalid_argument",
                                    message: "The active timeline has no size and frame rate yet (Automatic). Give it those of \""
                                             + items.get(innerId).name + "\" with set_timeline_settings first." })
        return JSON.stringify({ ok: true, clip: r.clip })
    }
    // For a clip monitor: the whole timeline as one clip, and its canvas (null: Automatic).
    function previewClips(id) {
        captureActive()
        var it = items.get(id)
        var inner = nestedClipsOf(id, "monitor"), len = it ? Nested.lengthOf(it) : 0, clips = []
        ;[[Nested.hasPicture(it), "V1"], [Nested.hasSound(it), "A1"]].forEach(function(x) {
            if (!x[0] || len <= 0) return
            clips.push({ clipId: "monitor" + x[1], trackId: x[1], clipKind: "timeline", nestedClips: inner, itemPath: "", effects: x[1] === "V1" ? Nested.withInnerGrade("", Nested.gradeOf(it)) : "",
                         startTime: 0, durationSeconds: len, sourceOffset: 0, hasVideo: x[1] === "V1", hasAudio: x[1] === "A1" })
        })
        var st = it ? normalizeSettings(it.settings) : null
        return { clips: clips, canvas: st && Nested.canvasOf(st) ? { width: Number(st.width), height: Number(st.height), fps: String(st.fps) } : null }
    }
    // Frames per second of a timeline, 0 = not known yet.
    function rateOf(id) {
        var it = items.get(id)
        return it ? Nested.rateOf(normalizeSettings(it.settings).fps) : 0
    }
    // Clip Information of a timeline: [{l, v, sub?, elide?, warn?}]. tc(seconds) -> text.
    function infoRows(id, tc) {
        revision
        var it = items.get(id), l = links.get(id), rows = []
        var file = l ? l.project : projectFile()
        rows.push({ l: "Timeline:", v: it ? it.name : l ? l.name : "-" })
        if (l || !String(id).includes(":")) {
            var cut = file.lastIndexOf("/"), f = Backend.projectFileInfo(file)
            rows.push({ l: "Project:", v: file.substring(cut + 1) + (l ? "" : " (this project)"), sub: file.substring(0, cut), elide: true })
            if (f.exists) {
                rows.push({ l: "Project file:", v: f.sizeText })
                rows.push({ l: "Saved:", v: f.modified })
            }
        }
        if (l && l.problem !== "") rows.push({ l: "Warning:", v: l.problem, warn: true })
        else if (l) rows.push({ l: "Link:", v: l.newer ? "A new version was saved, not loaded" : "Up to date", warn: l.newer === true })
        if (!it) return rows

        var st = normalizeSettings(it.settings), c = Nested.canvasOf(st), clips = Nested.clipsOf(it), n = Nested.counts(it), len = Nested.lengthOf(it)
        rows.push({ l: "Resolution:", v: c ? c.w + "x" + c.h : "Automatic" })
        rows.push({ l: "Frame Rate:", v: c ? Math.round(c.rate * 1000) / 1000 + " fps" : "Automatic" })
        if (c) rows.push({ l: "Aspect Ratio:", v: (c.w / c.h).toFixed(2) + ":1" })
        rows.push({ l: "Duration:", v: tc(len) + (c ? " (" + Math.round(len * c.rate) + " frames)" : "") })
        rows.push({ l: "Tracks:", v: n.videoTracks + " video, " + n.audioTracks + " audio" })
        var kinds = [n.video + " video", n.audio + " audio"]
        if (n.titles > 0) kinds.push(n.titles + (n.titles === 1 ? " title" : " titles"))
        if (n.timelines > 0) kinds.push(n.timelines + (n.timelines === 1 ? " timeline" : " timelines"))
        rows.push({ l: "Clips:", v: clips.length + ": " + kinds.join(", ") })
        rows.push({ l: "Transitions:", v: String(n.transitions) })
        var clipText = function(k) { return k + (k === 1 ? " clip" : " clips") }
        rows.push({ l: "Effects:", v: "on " + clipText(n.effects) + ", colour grade on " + clipText(n.grades) })
        rows.push({ l: "Source files:", v: String(Nested.mediaPaths(nestedClipsOf(id, "monitor"), 0, len + 1).length) })
        var missing = nestedMissing(id, 0, len + 1).length
        if (missing > 0) rows.push({ l: "Warning:", v: missing + (missing === 1 ? " source file" : " source files") + " missing", warn: true })
        var users = Nested.usersOf(items, id).filter(function(u) { return order.indexOf(u.id) >= 0 })
        rows.push({ l: "Used in:", v: users.length === 0 ? "-" : users.map(function(u) { return u.name + (u.count > 1 ? " (" + u.count + " times)" : "") }).join(", ") })
        return rows
    }
    // Before inner timelines are placed: "" or why not. An Automatic active
    // timeline takes over the size and rate of the first one, as it does from
    // the first video.
    function prepareNesting(innerIds) {
        for (var i = 0; i < innerIds.length; i++) {
            var r = nestingCheck(activeId, innerIds[i])
            if (!r.ok) return r.reason
            if (!r.takeCanvas) continue
            var own = liveSettings(), st = normalizeSettings(items.get(innerIds[i]).settings)
            own.width = st.width; own.height = st.height; own.fps = st.fps
            applySettingsToProject(own)
            syncActiveSettings()
            activeProfileChanged()
        }
        return ""
    }
    // The name a "timeline" clip shows: the inner one's, now ("" = it is gone).
    function nestedName(ref) {
        revision
        return items.has(ref) ? items.get(ref).name : ""
    }
    // ---- timelines of other projects ("linked") -------------------------------
    // Looked at, never written; nothing of them is stored here but where they are.
    // Their content is in `items` under the link's id ("lnk1", what is inside it
    // "lnk1:tl3") with the field `linked`, and not in `order`: whatever goes over
    // the project's own timelines does not see them. A link that cannot be read
    // has no item: its clips stay, marked as missing.
    property var links: new Map()       // id -> {id, project, projectRel, timelineId, name, seen, paths, | projectName, problem, files}
    // Other projects were saved: [{id, name, projectName}]. loadLinks() takes them over.
    signal linkedProjectsChanged(var list)
    signal linkProblem(string text)

    function projectDir() { return String(Backend.getSetting("project/location", "")) }
    function projectFile() {
        var name = String(Backend.getSetting("project/fileName", ""))
        return Backend.canonicalPath(projectDir() + "/" + name + (name.endsWith(".gpucs") ? "" : ".gpucs"))
    }
    // An error for what only the project's own timelines can do, or null.
    function notOwn(id) {
        var it = items.get(id), l = links.get(String(id).split(":")[0])
        if (!l || (it && !it.linked)) return null
        return { ok: false, code: "read_only", message: "\"" + l.name + "\" belongs to the project \"" + l.projectName + "\": open and change it there." }
    }
    function readLink(link) {
        var files = [], broken = "", top = null
        var r = Nested.linkedItems(link.id, link, function(l, dir) {
            var tries = [l.project]
            if (l.projectRel) tries.push((dir || projectDir()) + "/" + l.projectRel)
            for (var i = 0; i < tries.length; i++) {
                files.push(tries[i])
                var p = Backend.readProjectTimelines(tries[i])
                if (p.gone) continue
                if (!p.ok) { broken = p.error; return null }
                if (l === link) top = p
                files.push(p.path, p.dir + "/masks/objects.json")
                return { key: p.path, dir: p.dir, timelines: JSON.parse(p.timelines), objects: JSON.parse(p.objects || "[]") }
            }
            return null
        }, [projectFile()], "")
        r.items.forEach(function(it) { it.settings = normalizeSettings(it.settings) })
        return { items: r.items, reason: broken || r.reason, broken: broken !== "", files: files, project: top,
                 seen: r.items.length > 0 ? String(Qt.md5(Nested.linkedState(r.items))) : "" }
    }
    // It must have the size and rate of the timelines it is used in.
    function linkCanvasProblem(id, r) {
        var top = r.items.filter(function(it) { return it.id === id })[0]
        var c = top ? Nested.canvasOf(top.settings) : null
        for (var i = 0; top && i < order.length; i++) {
            var o = items.get(order[i])
            if (Nested.innerIds(o).indexOf(id) < 0) continue
            var own = Nested.canvasOf(o.settings)
            if (own && (!c || !Nested.sameCanvas(own, c)))
                return "It is " + (c ? Nested.canvasText(c) : "Automatic") + " now, \"" + o.name + "\" is " + Nested.canvasText(own) + ". They must be the same."
        }
        return ""
    }
    function putLinked(link, r) {
        Array.from(items.keys()).forEach(function(id) { if (id === link.id || id.indexOf(link.id + ":") === 0) items.delete(id) })
        link.files = r.files
        link.newer = false
        link.problem = r.reason || linkCanvasProblem(link.id, r)
        if (r.project) { link.project = r.project.path; link.projectName = r.project.name }
        if (link.problem !== "") return
        r.items.forEach(function(it) { items.set(it.id, it) })
        link.name = items.get(link.id).name
        link.seen = r.seen
    }
    function watchLinks() {
        var files = []
        links.forEach(function(l) { files = files.concat(l.files || []) })
        Backend.linkedProjects.setPaths(files)
        // their proxies: file as it is used here -> as its own project knows it
        var sources = ({})
        items.forEach(function(it) {
            if (!it.linked) return
            var paths = links.get(it.linked) ? links.get(it.linked).paths : ({}), was = new Map()
            for (var p in paths) was.set(Nested.plainPath(paths[p]), p)
            Nested.clipsOf(it).forEach(function(c) {
                var path = c.itemPath ? Nested.plainPath(c.itemPath) : ""
                if (path !== "") sources[path] = was.get(path) || path
            })
        })
        Backend.setLinkedProxySources(files, sources)
    }
    // From the project file. Returns the names of those that are not as they were seen last.
    function initLinks(list) {
        links = new Map()
        var changed = []
        ;(list || []).forEach(function(x) {
            if (!x || !/^lnk\d+$/.test(String(x.id)) || links.has(x.id)) return
            var l = { id: x.id, project: String(x.project || ""), projectRel: String(x.projectRel || ""), timelineId: String(x.timelineId || ""),
                      name: String(x.name || ""), seen: String(x.seen || ""), paths: x.paths || ({}), problem: "", files: [],
                      projectName: String(x.project || "").replace(/^.*\//, "").replace(/\.gpucs$/, "") }
            links.set(l.id, l)
            var was = l.seen
            putLinked(l, readLink(l))
            if (l.problem === "" && was !== "" && was !== l.seen) changed.push(l.name)
        })
        watchLinks()
        return changed
    }
    function linksForSave() {
        var out = [], dir = projectDir()
        links.forEach(function(l) {
            var o = { id: l.id, project: l.project, projectRel: Backend.relativeTo(dir, l.project), timelineId: l.timelineId, name: l.name, seen: l.seen }
            if (Object.keys(l.paths).length > 0) o.paths = l.paths
            out.push(o)
        })
        return out
    }
    function addLink(project, timelineId) {
        var path = Backend.canonicalPath(project), found = ""
        links.forEach(function(l) { if (l.project === path && l.timelineId === timelineId) found = l.id })
        if (found !== "") return { ok: true, id: found }
        var n = 1
        links.forEach(function(l) { n = Math.max(n, parseInt(l.id.substring(3)) + 1) })
        var l = { id: "lnk" + n, project: path, projectRel: "", timelineId: timelineId, name: "", seen: "", paths: ({}), problem: "", projectName: "", files: [] }
        var r = readLink(l)
        if (r.reason !== "") return bad(r.reason)
        links.set(l.id, l)
        putLinked(l, r)
        followNested(l.id)
        watchLinks()
        revision++
        return { ok: true, id: l.id, name: l.name }
    }
    function removeLink(id) {
        if (!links.has(id)) return bad("unknown link " + id)
        captureActive()
        var users = Nested.usersOf(items, id)       // a missing one has no item
        if (users.length > 0)
            return { ok: false, code: "in_use", message: "\"" + links.get(id).name + "\" is used in " + users.map(function(u) { return "\"" + u.name + "\"" }).join(", ")
                                                         + ". Remove it there first." }
        putLinked(links.get(id), { items: [], reason: "removed", files: [], project: null })
        links.delete(id)
        watchLinks()
        revision++
        return { ok: true, id: id }
    }
    // "Locate...": the same clips, from another file or timeline.
    function relocateLink(id, project, timelineId) {
        var l = links.get(id)
        if (!l) return bad("unknown link " + id)
        captureActive()
        var next = Object.assign({}, l, { project: Backend.canonicalPath(project), projectRel: "", timelineId: timelineId })
        var r = readLink(next), why = r.reason || linkCanvasProblem(id, r)
        if (why !== "") return bad(why)
        links.set(id, next)
        putLinked(next, r)
        // the others that were missing with the same file
        links.forEach(function(o) {
            if (o.problem === "" || o.project !== l.project) return
            var there = Object.assign({}, o, { project: next.project, projectRel: "" }), q = readLink(there)
            if (q.reason !== "" || linkCanvasProblem(o.id, q) !== "") return
            links.set(o.id, there)
            putLinked(there, q)
        })
        afterLinksChanged()
        return { ok: true, id: id }
    }
    // Takes over what the other projects have now.
    function loadLinks(ids) {
        captureActive()
        ids.forEach(function(id) {
            var l = links.get(id), r = l ? readLink(l) : null
            if (r && !r.broken) putLinked(l, r)
        })
        afterLinksChanged()
    }
    function afterLinksChanged() {
        watchLinks()
        revision++
        followLinked()
    }
    // The clips of linked timelines follow a new length in every timeline, also in
    // the open one, by the Push setting; one undo step each. The preview shows the new content.
    function followLinked() {
        if (busy()) { followLater.restart(); return }
        captureActive()
        var told = []
        order.forEach(function(id) { followNested(id, [], id === activeId).forEach(function(t) { if (told.indexOf(t) < 0) told.push(t) }) })
        if (workspace && workspace.updateTimelineEngine) workspace.updateTimelineEngine()
        revision++
        if (told.length > 0) timelinePanel().showTimelineNotice(told.join(" "))
    }
    property Timer followLater: Timer { interval: 200; onTriggered: followLinked() }       // a drag is going on

    // One of the files was written, deleted or is there again.
    function checkLinks(paths) {
        var changed = [], now = []
        links.forEach(function(l) {
            if (!(l.files || []).some(function(f) { return paths.indexOf(f) >= 0 })) return
            var r = readLink(l)
            if (r.broken) return                    // being written, or damaged: what was read stays
            var gone = r.reason !== ""
            if (gone && l.problem !== "") { l.files = r.files; return }
            if (gone || l.problem !== "") now.push(l.id)
            else if (r.seen === l.seen) l.newer = false
            else if ((l.newer = true)) changed.push({ id: l.id, name: l.name, projectName: l.projectName })
        })
        revision++
        if (now.length > 0) loadLinks(now)
        else watchLinks()
        now.forEach(function(id) {
            var l = links.get(id)
            if (l.problem !== "") linkProblem("The linked timeline \"" + l.name + "\" is missing: " + l.problem)
        })
        if (changed.length > 0) linkedProjectsChanged(changed)
    }
    property Connections linkWatch: Connections {
        target: Backend.linkedProjects
        function onChanged(paths) { checkLinks(paths) }
    }
    // [{id, name, projectName, project, problem, clips, length}] for lists
    function linkRows() {
        revision
        var out = []
        links.forEach(function(l) {
            var it = items.get(l.id)
            out.push({ id: l.id, name: l.name, projectName: l.projectName, project: l.project, timelineId: l.timelineId, problem: l.problem,
                       newer: l.newer === true,         // its project was saved since, and that was not loaded
                       clips: it ? Nested.clipsOf(it).length : 0, length: it ? Nested.lengthOf(it) : 0 })
        })
        return out
    }
    // The missing link a clip's timeline belongs to, "" = none.
    function missingLinkOf(ref) {
        revision
        return links.has(ref) && links.get(ref).problem !== "" ? ref : ""
    }
    // Links that cannot be read and are used on timeline `id` ("" = anywhere), at any depth: [{id, name}].
    function missingLinks(id) {
        var out = [], used = new Set()
        captureActive()
        ;(id ? [id] : order).forEach(function(x) {
            var todo = [x], seen = new Set(todo)
            while (todo.length > 0) Nested.innerIds(items.get(todo.pop())).forEach(function(y) {
                if (seen.has(y)) return
                seen.add(y); used.add(y)
                if (items.has(y)) todo.push(y)
            })
        })
        links.forEach(function(l) { if (l.problem !== "" && used.has(l.id)) out.push({ id: l.id, name: l.name }) })
        return out
    }

    // "" or why it cannot be deleted; `alsoDeleted`: ids that go with it.
    function deleteProblem(id, alsoDeleted) {
        if (!items.has(id)) return ""
        captureActive()
        return Nested.deleteProblem(items, id, alsoDeleted || [])
    }
    // The other timelines that must keep the same size and frame rate.
    function connectedTimelines(id) {
        captureActive()
        return Nested.connected(items, id).filter(function(x) { return x !== id })
    }

    // A NOT active timeline for the export: {clips, masterVolume, tracks: Map
    // trackId -> {silenced, volume, pan}} by the rules of the live timeline
    // (hidden video, muted / not soloed audio). null = no such timeline.
    function storedTracksOf(id) {
        followNested(id)
        var it = items.get(id)
        if (!it || !it.state) return null
        var tracks = it.state.tracks || [], solo = false, map = new Map(), i, t
        for (i = 0; i < tracks.length; i++) if (tracks[i].type === "audio" && tracks[i].solo === true) solo = true
        for (i = 0; i < tracks.length; i++) {
            t = tracks[i]
            map.set(t.trackId, { silenced: t.type === "video" ? t.hidden === true : (t.muted === true || (solo && t.solo !== true)),
                                 volume: t.volume !== undefined ? t.volume : 1.0, pan: t.pan !== undefined ? t.pan : 0.0 })
        }
        return { clips: it.state.clips || [], masterVolume: it.state.masterVolume !== undefined ? it.state.masterVolume : 1.0, tracks: map }
    }

    // Every timeline's steps for the History tab of Project Settings, newest
    // first: HistoryList rows with the timeline's name.
    function allHistoryRows() {
        var h = undoHistory(), out = []
        if (!h) return out
        for (var i = 0; i < order.length; i++) {
            var id = order[i], e = h.entriesOf(id === activeId ? "" : id)
            for (var k = 0; k < e.length; k++)
                out.push(Object.assign({}, e[k], { pos: k + 1, current: false, timelineId: id, timeline: items.get(id).name }))
        }
        out.sort(function(a, b) { return b.ts - a.ts || b.pos - a.pos })
        return out
    }

    // Forgets ONE timeline's history.
    function clearHistory(id) {
        var h = undoHistory()
        if (!h) return
        if (id === activeId) h.clear()
        else h.drop(id)
    }
    // Changed settings (canvas size, frame rate, clip fitting) are ONE undo
    // step of that timeline, active or not. Call it BEFORE its clips are
    // rescaled; `rescale` ({oldW,oldH,newW,newH} | null) is what will be done
    // to them: the step holds the settings and the transforms.
    // `group`: the same text on the steps of timelines changed together, undone
    // and redone together (planGroupStep()).
    function pushSettingsStep(id, from, to, rescale, group) {
        var h = undoHistory()
        if (!h || !items.has(id)) return
        var size = String(from.width) !== String(to.width) || String(from.height) !== String(to.height)
        var rate = String(from.fps) !== String(to.fps)
        if (!size && !rate && JSON.stringify(from.fit) === JSON.stringify(to.fit)) return
        var active = id === activeId
        var before = active ? timelinePanel().serializeTimelineState() : snapshotOfState(items.get(id).state)
        var after = rescale ? JSON.stringify(rescaleStateTransforms(JSON.parse(before), rescale)) : before
        h.pushSettingsStep(active ? "" : id, before, after, JSON.stringify(from), JSON.stringify(to),
                           size ? "Change timeline size" : rate ? "Change frame rate" : "Change clip fitting", group || "")
    }
    function newStepGroup() { return "g" + Date.now() + "_" + Math.floor(Math.random() * 100000) }

    // Undo / redo of a step that changed several timelines at once: the
    // others' part of it. -> {reason ("" = possible), parts}; applyGroupStep()
    // does it and returns what puts it back.
    function planGroupStep(steps) {
        var h = undoHistory(), plan = h.groupPlan(steps), verb = steps < 0 ? "undo" : "redo"
        var out = { reason: "", parts: [] }
        if (plan.groups === 0) return out
        plan.blocked = plan.blocked.filter(function(b) { return items.has(b.id) })      // not of an undone import
        if (plan.blocked.length > 0) {
            var b = plan.blocked[0]
            out.reason = "Cannot " + verb + ": it also changes \"" + items.get(b.id).name + "\", where \"" + b.label
                         + "\" was done since. " + (steps < 0 ? "Undo" : "Redo") + " that there first."
            return out
        }
        var ids = plan.items.map(function(x) { return x.id })
        var lost = connectedTimelines(activeId).filter(function(x) { return ids.indexOf(x) < 0 })
        if (lost.length > 0) {
            out.reason = "Cannot " + verb + ": \"" + items.get(lost[0]).name + "\" is connected and must change too, but this step is no longer in its history."
            return out
        }
        for (var i = 0; i < plan.items.length; i++) {
            var p = plan.items[i]
            if (!items.has(p.id)) continue
            var state = h.storedStateAfter(p.id, snapshotOfState(items.get(p.id).state), p.steps)
            if (state === "") { out.reason = "Cannot " + verb + " it in \"" + items.get(p.id).name + "\"."; return out }
            out.parts.push({ id: p.id, steps: p.steps, state: JSON.parse(state), settings: h.storedSettingsAfter(p.id, p.steps) })
        }
        return out
    }
    function applyGroupStep(parts) {
        var old = parts.map(function(p) {
            var it = items.get(p.id), was = { id: p.id, state: it.state, settings: it.settings }
            it.state = Object.assign({}, it.state, p.state)
            if (p.settings !== "") it.settings = normalizeSettings(JSON.parse(p.settings))
            return was
        })
        return function() { old.forEach(function(o) { var it = items.get(o.id); it.state = o.state; it.settings = o.settings }) }
    }
    // A stored timeline's state as TimelinePanel.serializeTimelineState()
    // would give it. A file never opened in this run may hold old waveform
    // paths: asked again, as loading does.
    function snapshotOfState(state) {
        var p = timelinePanel()
        var clips = ((state && state.clips) || []).map(function(c) {
            var o = p.clipRecord(c)
            if (o.sourceItemId && Backend.cacheManager)
                o.waveformPath = Backend.cacheManager.getWaveformPath(o.sourceItemId) || o.waveformPath
            return o
        })
        return p.stateText(((state && state.tracks) || []).map(p.trackRecord), clips, p.subtitles.records((state && state.subtitles) || []),
                           (state && state.timelineGrade) || [])
    }
    // Undo / redo of such a step (TimelinePanel.restoreTimelineState()).
    function restoreActiveSettings(st) {
        applySettingsToProject(st)
        syncActiveSettings()
        activeProfileChanged()
        revision++
    }

    // The default view for a brand-new timeline. `pps` mirrors TimelinePanel's
    // initial pixelsPerSecond (50); trackHeight 121 is the app default.
    function defaultView() {
        return { playhead_s: 0, pps: 50, contentX: 0, contentY: 0, trackHeight: 121 }
    }

    // ---- per-timeline settings --------------------------------------------
    // settings = {width, height, fps, fit: {scaling, anchorH, anchorV}}
    // (width/height/fps "auto" = Automatic). The LIVE profile is always the
    // ACTIVE timeline's: it sits in project/width|height|fps|fit* (everything
    // that builds or reads the canvas - TimelineEngine caps, fps snapping,
    // keyframes, the monitor, the Colour tab, the clip fitting of new clips -
    // reads those keys). switchTo() writes the target's settings there BEFORE
    // its state is loaded; captureActive() / syncActiveProfile() copy the
    // live values back into the active entry (the dialog or an "auto"
    // profile resolving can change them).

    // The live project/* values as a settings object.
    function liveSettings() {
        return {
            width: Backend.getSetting("project/width", "auto"),
            height: Backend.getSetting("project/height", "auto"),
            fps: Backend.getSetting("project/fps", "auto"),
            fit: {
                scaling: String(Backend.getSetting("project/fitScaling", "fit")),
                anchorH: String(Backend.getSetting("project/fitAnchorH", "center")),
                anchorV: String(Backend.getSetting("project/fitAnchorV", "center"))
            }
        }
    }

    // The default timeline settings (the live project profile + fit).
    function defaultSettings() { return liveSettings() }

    // A complete settings object: missing keys (older files: no `fit`) are
    // taken from the live project values.
    function normalizeSettings(st) {
        var live = liveSettings()
        var o = (st && typeof st === "object") ? st : {}
        var f = (o.fit && typeof o.fit === "object") ? o.fit : {}
        return {
            width: (o.width !== undefined && o.width !== null && o.width !== "") ? o.width : live.width,
            height: (o.height !== undefined && o.height !== null && o.height !== "") ? o.height : live.height,
            fps: (o.fps !== undefined && o.fps !== null && o.fps !== "") ? String(o.fps) : String(live.fps),
            fit: {
                scaling: f.scaling ? String(f.scaling) : live.fit.scaling,
                anchorH: f.anchorH ? String(f.anchorH) : live.fit.anchorH,
                anchorV: f.anchorV ? String(f.anchorV) : live.fit.anchorV
            }
        }
    }

    // Makes a timeline's settings the live profile (project/*).
    function applySettingsToProject(st) {
        var n = normalizeSettings(st)
        Backend.setSetting("project/width", n.width)
        Backend.setSetting("project/height", n.height)
        Backend.setSetting("project/fps", n.fps)
        Backend.setSetting("project/fitScaling", n.fit.scaling)
        Backend.setSetting("project/fitAnchorH", n.fit.anchorH)
        Backend.setSetting("project/fitAnchorV", n.fit.anchorV)
    }

    // The active entry's settings := the live project/* values.
    function syncActiveSettings() {
        if (activeId === "" || !items.has(activeId)) return
        var it = items.get(activeId)
        it.settings = liveSettings()
        items.set(activeId, it)
    }

    // Only the profile part (TimelinePanel.maybeResolveAutoProfile(): an
    // "auto" profile was just resolved from the first video clip). Runs
    // also while suppressCapture is set: the panel then loads THIS
    // (already active) timeline's clips.
    function syncActiveProfile() {
        if (activeId === "" || !items.has(activeId)) return
        var it = items.get(activeId)
        var n = normalizeSettings(it.settings)
        n.width = Backend.getSetting("project/width", "auto")
        n.height = Backend.getSetting("project/height", "auto")
        n.fps = String(Backend.getSetting("project/fps", "auto"))
        it.settings = n
        items.set(activeId, it)
    }

    // A NEW timeline's settings (Project Settings > Timelines "New", MCP
    // create_timeline): the profile last picked in the Timelines tab
    // (timelines/lastProfile), else Automatic; the clip fitting of the
    // active timeline.
    function newTimelineSettings() {
        var act = items.has(activeId) ? normalizeSettings(items.get(activeId).settings) : liveSettings()
        if (items.has(activeId) && !suppressCapture) act = liveSettings()   // the live values are current
        var fit = act.fit
        var last = String(Backend.getSetting("timelines/lastProfile", ""))
        var prof = null
        if (last !== "" && Backend.profileStore) {
            var all = Backend.profileStore.allProfiles()
            for (var i = 0; i < all.length; i++) if (all[i].name === last) { prof = all[i]; break }
        }
        if (!prof || prof.isAuto)
            return { width: "auto", height: "auto", fps: "auto", fit: fit }
        return { width: prof.w, height: prof.h, fps: String(prof.fps), fit: fit }
    }

    // ---- tracks of a stored timeline ----------------------------------------

    // {video, audio}: the track counts of a timeline state.
    function trackCounts(state) {
        var nv = 0, na = 0
        var tracks = (state && state.tracks) ? state.tracks : []
        for (var i = 0; i < tracks.length; i++) { if (tracks[i].type === "audio") na++; else nv++ }
        return { video: nv, audio: na }
    }

    // A copy of `state` with nv video / na audio tracks - only for a timeline
    // CREATED with New in the Timelines tab (a duplicate keeps its source's
    // tracks; an existing timeline's tracks are changed in the Editing
    // workspace only). Adding works like
    // TimelinePanel.addTrack() (V<max+1> on top, A<max+1> at the bottom);
    // removing takes only EMPTY tracks, the topmost video / bottom-most
    // audio first (a track holding clips is never removed).
    function withTrackCounts(state, nv, na) {
        var out = JSON.parse(JSON.stringify(state || emptyState()))
        if (!out.tracks) out.tracks = []
        var used = new Map()
        var clips = out.clips || []
        for (var i = 0; i < clips.length; i++) used.set(String(clips[i].trackId), true)
        var mk = function(trackId, type) {
            return { trackId: trackId, type: type, name: "", disabled: false, hidden: false,
                     muted: false, volume: 1.0, solo: false, pan: 0.0, locked: false }
        }
        var maxNum = function(type) {
            var m = 0
            for (var k = 0; k < out.tracks.length; k++) {
                if ((out.tracks[k].type === "audio") !== (type === "audio")) continue
                var n = parseInt(String(out.tracks[k].trackId).substring(1))
                if (!isNaN(n) && n > m) m = n
            }
            return m
        }
        var c = trackCounts(out)
        while (c.video < nv) { out.tracks.splice(0, 0, mk("V" + (maxNum("video") + 1), "video")); c.video++ }
        while (c.audio < na) { out.tracks.push(mk("A" + (maxNum("audio") + 1), "audio")); c.audio++ }
        while (c.video > nv) {
            var vi = -1
            for (var a = 0; a < out.tracks.length; a++)
                if (out.tracks[a].type !== "audio" && !used.has(String(out.tracks[a].trackId))) { vi = a; break }
            if (vi < 0) break
            out.tracks.splice(vi, 1); c.video--
        }
        while (c.audio > na) {
            var ai = -1
            for (var b = out.tracks.length - 1; b >= 0; b--)
                if (out.tracks[b].type === "audio" && !used.has(String(out.tracks[b].trackId))) { ai = b; break }
            if (ai < 0) break
            out.tracks.splice(ai, 1); c.audio--
        }
        return out
    }

    // ---- clip transforms of a stored timeline ---------------------------------

    function parseEffects(e) {
        if (!e) return []
        if (typeof e !== "string") return JSON.parse(JSON.stringify(e))
        if (e === "" || e === "[]") return []
        try { return JSON.parse(e) } catch (err) { return [] }
    }

    // How many clips of a stored state carry a real transform.
    function countStateTransforms(state) {
        var p = timelinePanel()
        if (!p || !p.effectsHaveRealTransform) return 0
        var n = 0
        var clips = (state && state.clips) ? state.clips : []
        for (var i = 0; i < clips.length; i++) if (p.effectsHaveRealTransform(parseEffects(clips[i].effects))) n++
        return n
    }

    // A copy of `state` with every clip transform rescaled from r.oldW x
    // r.oldH to r.newW x r.newH (TimelinePanel.rescaleEffectsTransforms - the
    // same maths the live timeline's "Rescale" uses).
    function rescaleStateTransforms(state, r) {
        var out = JSON.parse(JSON.stringify(state || emptyState()))
        var p = timelinePanel()
        if (!r || !p || !p.rescaleEffectsTransforms) return out
        var clips = out.clips || []
        var changed = 0
        for (var i = 0; i < clips.length; i++) {
            var fx = parseEffects(clips[i].effects)
            if (p.rescaleEffectsTransforms(fx, r.oldW, r.oldH, r.newW, r.newH)) {
                clips[i].effects = (typeof clips[i].effects === "string" || !clips[i].effects) ? JSON.stringify(fx) : fx
                changed++
            }
        }
        console.log("TimelineStore.rescaleStateTransforms:", r.oldW + "x" + r.oldH, "->", r.newW + "x" + r.newH, "-", changed, "clips")
        return out
    }

    // ---- "Virtual > Timeline clips" (ProjectBinModel.setTimelineClips()) ------
    function virtualClipData() {
        var p = timelinePanel(), out = []
        for (var i = 0; i < order.length; i++) {
            var id = order[i], it = items.get(id)
            // while a switch loads, the panel still shows the other timeline
            var live = id === activeId && !suppressCapture && p
            var n = live ? p.clipsModel.count : ((it.state && it.state.clips) || []).length
            var clips = []
            for (var k = 0; k < n; k++) {
                var c = live ? p.clipsModel.get(k) : it.state.clips[k]
                clips.push({ clipId: c.clipId, name: c.itemName, sourcePath: c.itemPath || "", src: c.sourceItemId || "",
                             track: c.trackId, start: c.startTime, dur: c.durationSeconds,
                             len: c.durationSeconds * (c.speed || 1), off: c.sourceOffset || 0, v: c.hasVideo === true, a: c.hasAudio === true,
                             link: c.linkedClipId || "", clipKind: c.clipKind || "", titleParams: c.titleParams || "",
                             timelineRef: c.timelineRef || "",
                             fx: !!p && p.hasListEffects(c.effects || ""), grade: !!p && p.hasActiveGrade(c.effects || "") })
            }
            out.push({ id: id, name: it.name, clips: clips })
        }
        linkRows().forEach(function(l) {
            out.push({ id: l.id, name: l.name, linked: l.projectName, project: l.project, problem: l.problem, newer: l.newer, clipCount: l.clips, length: l.length })
        })
        return JSON.stringify(out)
    }

    // ---- source files of the stored (non-active) timelines --------------------

    function forEachStoredClip(fn) {
        for (var i = 0; i < order.length; i++) {
            if (order[i] === activeId) continue
            var st = items.get(order[i]).state
            var clips = (st && st.clips) ? st.clips : []
            for (var k = 0; k < clips.length; k++) fn(clips[k])
        }
    }
    function storedMediaPaths() {
        var out = []
        var add = function(c) { out.push({ itemPath: c.itemPath || "", clipKind: c.clipKind || "" }) }
        forEachStoredClip(add)
        items.forEach(function(it) { if (it.linked) Nested.clipsOf(it).forEach(add) })
        return out
    }
    // Relink (TimelinePanel.relinkSourcePaths()): the clips whose path, in any
    // spelling, is a key of oldToNew. The old spellings found are added to
    // `spellings` for the undo snapshots. Returns the number of clips changed.
    function relinkStoredClips(oldToNew, spellings) {
        var n = 0
        forEachStoredClip(function(c) {
            if (!c.itemPath) return
            var plain = Backend.mediaAvailability.localPath(c.itemPath)
            if (!oldToNew.has(plain)) return
            spellings.set(c.itemPath, oldToNew.get(plain))
            c.itemPath = oldToNew.get(plain)
            n++
        })
        // of a linked timeline: remembered here, its project is not written
        items.forEach(function(it) {
            if (it.linked) Nested.clipsOf(it).forEach(function(c) {
                var plain = c.itemPath ? Backend.mediaAvailability.localPath(c.itemPath) : "", to = oldToNew.get(plain)
                if (!to) return
                var paths = links.get(it.id.split(":")[0]).paths
                Object.keys(paths).forEach(function(k) { if (paths[k] === plain) paths[k] = to })
                paths[plain] = to
                c.itemPath = to
                n++
            })
        })
        if (n > 0) revision++
        return n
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

    // Names of linked timelines that changed since this project was saved (main.qml says it).
    property var linksChangedAtOpen: []
    property bool linksFollowed: false      // their clips have been given the present lengths since the opening
    // Fill the store from a parsed `timelines` object. Returns false (and
    // leaves the store empty) when the object has no items.
    function initFromProject(tl) {
        suppressCapture = true
        clearAllHistories()
        items = new Map()
        links = new Map()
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
                settings: normalizeSettings(it.settings),
                view: (it.view && typeof it.view === "object") ? it.view : defaultView(),
                state: (it.state && typeof it.state === "object") ? it.state : emptyState()
            })
            order.push(id)
            var m = /^tl(\d+)$/.exec(id)
            if (m) nextId = Math.max(nextId, parseInt(m[1]) + 1)
        }
        if (tl.nextId && typeof tl.nextId === "number" && tl.nextId > nextId) nextId = tl.nextId
        activeId = (tl.active && items.has(String(tl.active))) ? String(tl.active) : order[0]
        linksChangedAtOpen = initLinks(tl.linked)
        linksFollowed = false
        revision++
        return order.length > 0
    }

    // One timeline ("Timeline 1") from a single editing state (the Kdenlive
    // importer / a wrapped single-timeline project).
    function initSingle(state, settings) {
        suppressCapture = true
        clearAllHistories()
        items = new Map()
        initLinks([])
        order = []
        nextId = 2
        var id = "tl1"
        items.set(id, {
            id: id,
            name: "Timeline 1",
            comment: "",
            settings: normalizeSettings(settings),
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

    // Saves the live active timeline's state + view (and the live profile /
    // fit, unless keepSettings) into its store entry.
    function captureActive(keepSettings) {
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
        if (!keepSettings) it.settings = liveSettings()
        items.set(activeId, it)
    }

    // The whole `timelines` object, in display order (the active entry stays
    // where it is; `active` only references it).
    function getTimelinesJSONObject() {
        // Last line of defence: a project without a timeline would be saved
        // without the clips the panel shows. Make it one.
        var p = timelinePanel()
        if (order.length === 0 && p && p.clipsModel.count > 0 && workspace && workspace.getProjectJSON) {
            console.warn("TimelineStore: clips without a timeline - saving them as Timeline 1")
            initSingle(JSON.parse(workspace.getProjectJSON()), null)
            suppressCapture = false
        }
        captureActive()
        var arr = []
        for (var i = 0; i < order.length; i++) {
            var it = items.get(order[i])
            arr.push({ id: it.id, name: it.name, comment: it.comment || "", settings: normalizeSettings(it.settings), view: it.view, state: it.state })
        }
        var out = { count: order.length, active: activeId, nextId: nextId, items: arr }
        if (links.size > 0) out.linked = linksForSave()
        return out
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
        if (notOwn(id)) return notOwn(id)
        if (!items.has(id))
            return { ok: false, code: "not_found", message: "unknown timelineId " + id + " (known: " + order.join(", ") + ")" }
        if (busy())
            return { ok: false, code: "busy", message: "the timeline is busy (a drag/trim/edit is in progress)" }

        var e = timelineEngine()
        if (e && e.playing) e.pause()

        flushPending()
        captureActive()
        var h = undoHistory()
        if (h) h.stash(activeId)
        var followed = followNested(id)
        var it = items.get(id)
        // Read the target's view NOW: after loadProjectJSON (below) a
        // binding-triggered captureActive can overwrite it with the
        // not-yet-restored panel state, so keep a reference here.
        pendingView = it.view
        suppressCapture = true
        activeId = id
        // The target's profile + fit become the live ones BEFORE its state
        // is loaded: loadProjectJSON() -> setClips() then builds the track
        // caps with the new canvas (TimelineEngine rebuilds fully when the
        // canvas differs from the one it built last).
        it.settings = normalizeSettings(it.settings)
        items.set(id, it)
        applySettingsToProject(it.settings)
        revision++

        if (dlg) {
            dlg.reset()
            dlg.open()
            dlg.setStep("Switching timeline...")
        }
        if (workspace && workspace.loadProjectJSON) {
            switching = true
            try { workspace.loadProjectJSON(JSON.stringify(it.state), dlg || null) }
            finally { switching = false }
        }
        if (h) h.take(id)

        // suppressCapture stays true until restorePendingView() has applied
        // the saved view (playhead/zoom/scroll), so no capture reads the
        // panel before its view is restored.
        Qt.callLater(restorePendingView)
        switched(id)
        if (followed.length > 0) Qt.callLater(function() { timelinePanel().showTimelineNotice(followed.join(" ")) })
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
        items.set(alloc.id, { id: alloc.id, name: nm, comment: "", settings: newTimelineSettings(), view: defaultView(), state: emptyState() })
        order.push(alloc.id)
        revision++
        return switchTo(alloc.id, null)
    }

    function duplicate(id, name) {
        if (notOwn(id)) return notOwn(id)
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
            comment: src.comment || "",
            settings: JSON.parse(JSON.stringify(normalizeSettings(src.settings))),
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

    // --- timeline files: ours (TimelineFile.h) and OpenTimelineIO ---------------

    // The chosen timelines as OtioFormat::write() and FcpxmlFormat::write() take them: {timelines, media} (JSON strings).
    function otioData(ids) {
        flushPending()
        captureActive()
        var p = timelinePanel()
        var list = [], media = ({})
        var need = new Set(ids)          // and those inside them
        need.forEach(function(id) { Nested.innerIds(items.get(id)).forEach(function(x) { need.add(x) }) })
        need.forEach(function(id) { if (links.has(id) && !items.has(id)) need.delete(id) })
        var ids2 = Array.from(items.keys()).filter(function(id) { return need.has(id) && items.get(id).linked })
        var all = order.concat(ids2)
        for (var i = 0; i < all.length; i++) {
            if (!need.has(all[i])) continue
            var it = items.get(all[i])
            var st = normalizeSettings(it.settings)
            var clips = (it.state && it.state.clips) || []
            var first = null
            clips.forEach(function(c) {
                if (!c.itemPath) return
                if (c.hasVideo && c.sourceItemId && (!first || c.startTime < first.startTime)) first = c
                if (media[c.itemPath] !== undefined) return
                var len = p ? p.sourceLengthOf(c) : -1
                var m = { duration: isFinite(len) && len > 0 ? len : 0 }, bin = Backend.projectBinModel
                var info = c.sourceItemId ? bin.getItemMetadata(c.sourceItemId) : ({})
                if (info.path) {
                    var size = /^(\d+)\s*x\s*(\d+)/.exec(info.resolution || "")
                    if (size) { m.width = Number(size[1]); m.height = Number(size[2]) }
                    if (parseFloat(info.frameRate) > 0) m.fps = String(info.frameRate)
                    m.hasVideo = bin.itemHasVideo(c.sourceItemId)
                    m.hasAudio = bin.itemHasAudio(c.sourceItemId)
                }
                media[c.itemPath] = m
            })
            // an "auto" rate that was never resolved: the first video's own
            if (!(parseFloat(st.fps) > 0) && first) {
                var md = Backend.projectBinModel.getItemMetadata(first.sourceItemId)
                if (md && parseFloat(md.frameRate) > 0) st.fps = String(md.frameRate)
            }
            list.push({ id: all[i], inner: ids.indexOf(all[i]) < 0, name: it.name, comment: it.comment || "", settings: st, state: it.state })
        }
        return { timelines: JSON.stringify(list), media: JSON.stringify(media) }
    }

    // Adds timelines read from a file (OtioFormat::read(): their clip ids are new
    // already) to the project, their media to a bin folder, and shows the first one.
    function importTimelines(list, folderName, dlg) {
        if (!list.length) return bad("no timeline was chosen.")
        if (busy()) return { ok: false, code: "busy", message: "the timeline is busy (a drag/trim/edit is in progress)" }
        flushPending()
        captureActive()
        var bin = Backend.projectBinModel, folder = "", known = new Map(), added = [], from = activeId, binIds = []
        var ids = new Map()              // the file's key -> the new timeline's id
        list.forEach(function(t) { t.alloc = allocTimeline(); ids.set(t.key, t.alloc.id) })
        list.forEach(function(t) {
            (t.state.clips || []).forEach(function(c) {
                if (c.timelineRef) c.timelineRef = ids.get(c.timelineRef)
                if (!c.itemPath) return
                if (!known.has(c.itemPath)) {
                    var id = bin.itemIdForPath(c.itemPath)
                    if (id === "") {
                        if (folder === "") { folder = bin.addFolder(folderName, ""); binIds.push(folder) }
                        bin.addFile(c.itemPath, folder)
                        id = bin.itemIdForPath(c.itemPath)
                        binIds.push(id)
                    }
                    known.set(c.itemPath, id)
                }
                c.sourceItemId = known.get(c.itemPath)
            })
            var alloc = t.alloc
            items.set(alloc.id, { id: alloc.id, name: uniqueName(String(t.name || "").trim() || ("Timeline " + alloc.n)),
                                  comment: t.comment || "", settings: normalizeSettings(t.settings),
                                  view: defaultView(), state: t.state })
            order.push(alloc.id)
            added.push(alloc.id)
        })
        revision++
        var s = switchTo(added[0], dlg || null)
        if (s.ok) markImport(added, from, binIds)
        return s.ok ? { ok: true, ids: added } : s
    }

    // ---- the import as an undo step ----
    // The first step of every timeline that came with one import has the group
    // "import:" + {ids, from (the timeline that was open), bin (the items it added)}.
    // Undo in any of them takes all of them away and opens `from`, where the redo
    // step waits; what redo puts back is kept in undoneImports until the project
    // is closed.
    property var undoneImports: new Map()       // group -> {items: [store entries], bin, shown}
    function markImport(ids, from, binIds) {
        var h = undoHistory()
        if (!h) return
        var group = "import:" + JSON.stringify({ ids: ids, from: from, bin: binIds })
        ids.forEach(function(id) { h.addMark(id === activeId ? "" : id, "Import timeline", group) })
    }
    // A move in the Project Bin is a step of the open timeline (group "bin:" + the move).
    property Connections binWatch: Connections {
        target: Backend.projectBinModel
        function onItemsMoved(moveJson, text) { var h = undoHistory(); if (h) h.pushOutside(text, "bin:" + moveJson) }
    }
    // The next `steps` ones outside the timeline: {moves: those in the bin, in the order
    // they are taken, only: nothing else is among them}
    function binStepsIn(steps) {
        var h = undoHistory(), e = h.entriesOf(""), done = h.undoCount, moves = []
        for (var i = 0; i < Math.abs(steps); i++) {
            var x = e[steps < 0 ? done - 1 - i : done + i]
            if (x && x.group.indexOf("bin:") === 0) moves.push(x.group.substring(4))
        }
        return { moves: moves, only: moves.length === Math.abs(steps) }
    }
    // "" or what did not go as it was
    function stepBinMoves(moves, undo) {
        var all = true
        moves.forEach(function(m) { all = Backend.projectBinModel.stepMove(m, undo) && all })
        return all ? "" : "Not everything could go back in the Project Bin: an item or a folder is no longer there."
    }
    // The first import step among the next `steps` ones of the open timeline:
    // {group, label, before: the steps to do ahead of it} or null.
    function importStepIn(steps) {
        var h = undoHistory(), e = h.entriesOf(""), done = h.undoCount
        for (var i = 0; i < Math.abs(steps); i++) {
            var x = e[steps < 0 ? done - 1 - i : done + i]
            if (x && x.group.indexOf("import:") === 0) return { group: x.group, label: x.label, before: steps < 0 ? -i : i }
        }
        return null
    }
    // Both return "" or why not.
    function undoImport(group) {
        var h = undoHistory(), info = JSON.parse(group.substring(7))
        if (busy()) return "The timeline is busy."
        captureActive()
        var ids = info.ids.filter(function(id) { return items.has(id) })
        var rest = order.filter(function(id) { return ids.indexOf(id) < 0 })
        if (rest.length === 0) return "Cannot undo the import: a project needs a timeline, and there is no other one."
        for (var i = 0; i < ids.length; i++) {
            var name = "\"" + items.get(ids[i]).name + "\""
            var done = h.entriesOf(ids[i] === activeId ? "" : ids[i]).filter(function(e) { return !e.undone })
            if (done.length === 0) return "Cannot undo the import: the history of " + name + " was cleared. Delete the timeline instead."
            if (done.length > 1 || done[0].group !== group)
                return "Cannot undo the import: " + name + " came with it, and \"" + done[done.length - 1].label + "\" was done there since. Undo that there first."
            var used = deleteProblem(ids[i], ids)
            if (used !== "") return "Cannot undo the import: " + used
        }
        var shown = activeId
        h.move(-1)
        var s = switchTo(rest.indexOf(info.from) >= 0 ? info.from : rest[0], null)
        if (!s.ok) { h.move(1); return s.message }
        var data = { shown: shown, items: ids.map(function(id) { return items.get(id) }), bin: "[]" }
        ids.forEach(function(id) { if (id !== shown) h.moveStored(id, -1); items.delete(id) })
        order = rest
        revision++
        // sources that another timeline uses by now stay
        var inUse = new Set()
        items.forEach(function(it) { (it.state.clips || []).forEach(function(c) { inUse.add(c.sourceItemId) }) })
        var gone = info.bin.filter(function(id) { return !inUse.has(id) })
        if (gone.indexOf(Backend.selectedProjectBinItemId) >= 0) Backend.selectedProjectBinItemId = ""
        data.bin = Backend.projectBinModel.takeItems(gone)
        undoneImports.set(group, data)
        h.addMark("", "Import timeline", group, true)
        return ""
    }
    function redoImport(group) {
        var h = undoHistory(), data = undoneImports.get(group)
        if (!data) return "Cannot redo the import. Import the file again."
        if (busy()) return "The timeline is busy."
        Backend.projectBinModel.addPlannedItems(data.bin)
        data.items.forEach(function(it) {
            it.name = uniqueName(it.name)
            items.set(it.id, it)
            order.push(it.id)
            h.moveStored(it.id, 1)
        })
        h.takeRedoMark()
        undoneImports.delete(group)
        revision++
        var s = switchTo(data.shown, null)
        return s.ok ? "" : s.message
    }

    // The timelines of the project as TimelineFile::write() takes them (JSON string).
    function timelineFileData() {
        flushPending()
        captureActive()
        // the content of linked ones goes along like that of the project's own
        var linked = Array.from(items.keys()).filter(function(id) { return items.get(id).linked })
        return JSON.stringify(order.concat(linked).map(function(id) {
            var it = items.get(id)
            return { id: id, name: it.name, comment: it.comment || "", settings: normalizeSettings(it.settings), state: it.state }
        }))
    }
    // Adds the timelines `keys` of one of our files (Backend.readTimelines().file),
    // those inside them and their sources, and shows the first chosen one.
    function importTimelineFile(fileJson, keys, dlg) {
        if (busy()) return { ok: false, code: "busy", message: "the timeline is busy (a drag/trim/edit is in progress)" }
        flushPending()
        captureActive()
        var plan = Backend.planTimelineImport(fileJson, keys, order.map(function(id) { return items.get(id).name }), nextId)
        if (!plan.ok) return { ok: false, code: "invalid_file", message: plan.error }
        var list = JSON.parse(plan.timelines), from = activeId, ids = list.map(function(t) { return t.id })
        Backend.projectBinModel.addPlannedItems(plan.bin)
        nextId = plan.nextId
        list.forEach(function(t) {
            items.set(t.id, { id: t.id, name: t.name, comment: t.comment, settings: normalizeSettings(t.settings),
                              view: defaultView(), state: t.state })
            order.push(t.id)
        })
        revision++
        var s = switchTo(list.find(function(t) { return !t.inner }).id, dlg || null)
        if (s.ok) markImport(ids, from, JSON.parse(plan.bin).map(function(b) { return b.item.id }))
        return s.ok ? { ok: true, ids: ids, notes: plan.notes } : s
    }

    function uniqueName(name) {
        var used = order.map(function(id) { return items.get(id).name })
        for (var n = 2, out = name; used.indexOf(out) >= 0; n++) out = name + " " + n
        return out
    }

    function rename(id, name) {
        if (notOwn(id)) return notOwn(id)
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
        if (notOwn(id)) return notOwn(id)
        if (!items.has(id))
            return { ok: false, code: "not_found", message: "unknown timelineId " + id + " (known: " + order.join(", ") + ")" }
        if (order.length <= 1)
            return { ok: false, code: "invalid_argument", message: "cannot delete the last timeline" }
        var used = deleteProblem(id)
        if (used !== "") return { ok: false, code: "in_use", message: used }
        var idx = order.indexOf(id)
        if (id === activeId) {
            var neighbor = (idx + 1 < order.length) ? order[idx + 1] : order[idx - 1]
            var sw = switchTo(neighbor, null)
            if (!sw.ok) return sw
        }
        items.delete(id)
        clearHistory(id)
        order.splice(order.indexOf(id), 1)
        revision++
        return { ok: true, id: id }
    }

    // --- Project Settings > Timelines (OK) ------------------------------------

    // Applies the Timelines tab's rows (ProjectSettingsDialog.timelinesPlan)
    // in one go, in a safe order: new timelines (created with the row's
    // track counts) and duplicates (the source's tracks), names + notes, per-timeline settings (+ the
    // stored transform rescale of the non-live ones), the row order, the
    // switch when the live timeline was deleted, then the deletes. Existing
    // timelines' tracks are never touched here (Editing workspace only). The
    // live (kept) timeline's profile is already in project/* (commitSettings
    // wrote it); its rescale + rebuild are done by main.qml.
    //   plan = {rows: [{key, id ("" for new), isNew, dupOf (a store id or ""),
    //                   name, comment, settings, vTracks, aTracks (New only), active,
    //                   rescale ({oldW,oldH,newW,newH} | null)}]}
    //   plan.liveRescale: the live timeline's rescale, done by main.qml.
    // Returns {ok, switched, activeId}.
    function applyDialogPlan(plan) {
        if (!plan || !plan.rows || plan.rows.length === 0) return { ok: false, switched: false }
        var rows = plan.rows
        var liveId = activeId
        var finalRow = null
        for (var f = 0; f < rows.length; f++) if (rows[f].active) { finalRow = rows[f]; break }
        if (!finalRow) finalRow = rows[0]
        var liveStays = !finalRow.isNew && finalRow.id === liveId
        // The live timeline's own settings as they were before commitSettings
        // wrote the new active row's profile into project/* (only needed
        // when it is left: see below).
        var liveBefore = items.has(liveId) ? normalizeSettings(items.get(liveId).settings) : null

        flushPending()
        captureActive(!liveStays)

        // 1. new + duplicated timelines (no switch)
        var keyToId = new Map()
        for (var i = 0; i < rows.length; i++) {
            var r = rows[i]
            if (!r.isNew) continue
            var st = (r.dupOf && items.has(r.dupOf)) ? remapClipIds(items.get(r.dupOf).state) : emptyState()
            if (r.rescale) st = rescaleStateTransforms(st, r.rescale)
            // New: the row's track counts; Duplicate: the source's tracks as they are
            if (!r.dupOf) st = withTrackCounts(st, r.vTracks, r.aTracks)
            var alloc = allocTimeline()
            var nm = (r.name && String(r.name).trim() !== "") ? String(r.name).trim() : ("Timeline " + alloc.n)
            items.set(alloc.id, { id: alloc.id, name: nm, comment: r.comment || "",
                                  settings: normalizeSettings(r.settings), view: defaultView(), state: st })
            keyToId.set(String(r.key), alloc.id)
        }

        // 2. names, notes, settings (+ stored rescale); connected timelines
        // that change size or rate do it in one undo step
        var groups = new Map()
        function groupFor(id, from, to) {
            var x = Nested.canvasOf(from), y = Nested.canvasOf(to)
            if (!x || !y || Nested.sameCanvas(x, y)) return ""
            var all = Nested.connected(items, id)
            if (all.length < 2) return ""
            if (!groups.has(all[0])) groups.set(all[0], newStepGroup())
            return groups.get(all[0])
        }
        for (var j = 0; j < rows.length; j++) {
            var e = rows[j]
            if (e.isNew || !items.has(e.id)) continue
            var it = items.get(e.id)
            if (e.name !== undefined && String(e.name).trim() !== "") it.name = String(e.name).trim()
            it.comment = e.comment || ""
            var oldSettings = (e.id === liveId && liveBefore) ? liveBefore : normalizeSettings(it.settings)
            pushSettingsStep(e.id, oldSettings, normalizeSettings(e.settings),
                             (e.id === liveId && liveStays) ? plan.liveRescale : e.rescale,
                             groupFor(e.id, oldSettings, e.settings))
            if (!(e.id === liveId && liveStays) && e.rescale)
                it.state = rescaleStateTransforms(it.state, e.rescale)
            it.settings = normalizeSettings(e.settings)
            items.set(e.id, it)
        }

        // 3. order = the rows' order; deleted ones are dropped below
        var newOrder = []
        for (var k = 0; k < rows.length; k++) {
            var id = rows[k].isNew ? keyToId.get(String(rows[k].key)) : rows[k].id
            if (id && items.has(id) && newOrder.indexOf(id) < 0) newOrder.push(id)
        }
        var deleted = order.filter(function(x) { return newOrder.indexOf(x) < 0 })

        // One that is still used in a kept timeline stays (the dialog says so before).
        for (var again = true; again;) {        // what a staying one uses stays too
            again = false
            for (var x = deleted.length - 1; x >= 0; x--) {
                var why = Nested.deleteProblem(items, deleted[x], deleted)
                if (why === "") continue
                console.warn("TimelineStore.applyDialogPlan: not deleted:", why)
                newOrder.push(deleted[x])
                deleted.splice(x, 1)
                again = true
            }
        }

        // 4. the live timeline was deleted: switch to the row that is active
        var finalId = finalRow.isNew ? keyToId.get(String(finalRow.key)) : finalRow.id
        var switchedOk = false
        if (!liveStays && finalId && items.has(finalId)) {
            // The leaving timeline keeps ITS profile (switchTo() captures
            // project/* into it; commitSettings already wrote the new one's).
            if (liveBefore && items.has(liveId)) applySettingsToProject(liveBefore)
            order = newOrder.concat(deleted)
            var sw = switchTo(finalId, null)
            switchedOk = !!(sw && sw.ok)
            if (!switchedOk) console.warn("TimelineStore.applyDialogPlan: switch to", finalId, "failed:", sw ? sw.message : "")
        }

        // 5. deletes (never the timeline that is still live)
        for (var d = 0; d < deleted.length; d++) {
            if (deleted[d] === activeId) { newOrder.push(deleted[d]); continue }
            items.delete(deleted[d])
            clearHistory(deleted[d])
        }
        order = newOrder
        revision++
        return { ok: true, switched: switchedOk, activeId: activeId }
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
                settings: normalizeSettings(it.settings),
                trackCounts: trackCounts(it.state)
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
                settings: normalizeSettings(it.settings),
                trackCounts: trackCounts(it.state)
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
        var out = { ok: true, timelines: listItems() }
        if (links.size > 0) out.linked = linkRows()         // of other projects: can be placed, not changed
        return JSON.stringify(out)
    }

    function switchTimelineJson(id) {
        return JSON.stringify(switchTo(id, null))
    }

    function createTimelineJson(name, duplicateOf, optsJson) {
        var opts = {}
        if (optsJson) { try { opts = JSON.parse(String(optsJson)) } catch (e) { opts = {} } }
        return JSON.stringify(createWithOptions(name, duplicateOf, opts))
    }

    function setTimelineSettingsJson(id, argsJson) {
        var a = {}
        if (argsJson) { try { a = JSON.parse(String(argsJson)) } catch (e) { a = {} } }
        return JSON.stringify(setSettings(id, a))
    }

    // ---- per-timeline settings from MCP ---------------------------------------

    function bad(msg) { return { ok: false, code: "invalid_argument", message: msg } }

    // {ok, settings} | {ok:false,...}: `base` (a normalized settings object)
    // with the profile / fit arguments of create_timeline / set_timeline_settings
    // applied: auto (Automatic: the first clip's size + rate), width + height
    // (both, even, 16..8192), fps (one of the profile rates), fit {scaling,
    // anchorH, anchorV}.
    function settingsFromArgs(base, a) {
        var out = JSON.parse(JSON.stringify(base))
        var hasW = a.width !== undefined, hasH = a.height !== undefined
        if (a.auto === true) {
            if (hasW || hasH || a.fps !== undefined)
                return bad("auto: true cannot be combined with width / height / fps.")
            out.width = "auto"; out.height = "auto"; out.fps = "auto"
        } else {
            if (hasW !== hasH) return bad("width and height go together: give both.")
            if (hasW) {
                var w = Number(a.width), h = Number(a.height)
                if (!(Number.isInteger(w) && Number.isInteger(h)) || w < 16 || h < 16 || w > 8192 || h > 8192)
                    return bad("width and height must be whole numbers between 16 and 8192.")
                if (w % 2 || h % 2) return bad("width and height must be even (4:2:0 video needs even dimensions).")
                out.width = w; out.height = h
            }
            if (a.fps !== undefined) {
                var rates = Backend.profileStore ? Backend.profileStore.supportedFps() : ["23.98", "24", "25", "29.97", "30", "50", "59.94", "60"]
                var v = Number(a.fps), hit = ""
                for (var i = 0; i < rates.length; i++)
                    if (String(a.fps).trim() === rates[i] || (!isNaN(v) && Math.abs(Number(rates[i]) - v) < 0.01)) { hit = rates[i]; break }
                if (hit === "") return bad("fps must be one of " + rates.join(", ") + ".")
                out.fps = hit
            }
            if ((hasW || a.fps !== undefined) && (String(out.width) === "auto" || String(out.fps) === "auto"))
                return bad("an Automatic profile cannot be changed in part: give width, height and fps together.")
        }
        if (a.fit !== undefined) {
            var f = a.fit || {}
            var modes = ["fill", "fit", "width", "height", "none", "stretch"]
            if (f.scaling !== undefined) {
                if (modes.indexOf(String(f.scaling)) < 0) return bad("fit.scaling must be one of " + modes.join(", ") + ".")
                out.fit.scaling = String(f.scaling)
            }
            if (f.anchorH !== undefined) {
                if (["left", "center", "right"].indexOf(String(f.anchorH)) < 0) return bad("fit.anchorH must be left, center or right.")
                out.fit.anchorH = String(f.anchorH)
            }
            if (f.anchorV !== undefined) {
                if (["top", "center", "bottom"].indexOf(String(f.anchorV)) < 0) return bad("fit.anchorV must be top, center or bottom.")
                out.fit.anchorV = String(f.anchorV)
            }
        }
        return { ok: true, settings: out }
    }

    // {oldW, oldH, newW, newH} when the canvas SIZE changes between two
    // settings objects with known sizes, else null.
    function sizeChange(from, to) {
        var ow = Number(from.width), oh = Number(from.height), nw = Number(to.width), nh = Number(to.height)
        if (!(ow > 0 && oh > 0 && nw > 0 && nh > 0)) return null
        if (ow === nw && oh === nh) return null
        return { oldW: ow, oldH: oh, newW: nw, newH: nh }
    }

    function rescaleNeeded(transforms, sc, a) {
        if (sc && transforms > 0 && typeof a.rescale !== "boolean")
            return { ok: false, code: "rescale_required",
                     message: transforms + " clip(s) carry a transform and the canvas changes " + sc.oldW + "x" + sc.oldH
                              + " -> " + sc.newW + "x" + sc.newH + ": pass rescale: true (positions / sizes follow the"
                              + " canvas) or rescale: false (keep the pixel values)." }
        return null
    }

    // create_timeline with its optional settings (create() / duplicate() +
    // profile, fit, track counts for an EMPTY timeline, notes). Everything is
    // checked before anything is created.
    function createWithOptions(name, duplicateOf, o) {
        o = o || {}
        var dup = duplicateOf !== undefined && duplicateOf !== null && duplicateOf !== ""
        var hasTracks = o.videoTracks !== undefined || o.audioTracks !== undefined
        if (dup && hasTracks)
            return bad("videoTracks / audioTracks are only for a new empty timeline; a duplicate keeps its source's tracks.")
        if (dup && !items.has(duplicateOf))
            return { ok: false, code: "not_found", message: "unknown timelineId " + duplicateOf + " (known: " + order.join(", ") + ")" }
        var nv = o.videoTracks !== undefined ? Number(o.videoTracks) : 2
        var na = o.audioTracks !== undefined ? Number(o.audioTracks) : 2
        if (!Number.isInteger(nv) || nv < 1 || nv > 99) return bad("videoTracks must be 1..99.")
        if (!Number.isInteger(na) || na < 0 || na > 99) return bad("audioTracks must be 0..99.")
        var hasSettings = o.auto !== undefined || o.width !== undefined || o.height !== undefined
                          || o.fps !== undefined || o.fit !== undefined
        if (busy()) return { ok: false, code: "busy", message: "the timeline is busy (a drag/trim/edit is in progress)" }

        if (dup) {
            if (duplicateOf === activeId) { flushPending(); captureActive() }
            var src = items.get(duplicateOf)
            if (hasSettings && o.auto === true && src.state && src.state.clips && src.state.clips.length > 0)
                return bad("auto: true is only for a timeline without clips.")
            var srcSt = normalizeSettings(src.settings)
            var dr = hasSettings ? settingsFromArgs(srcSt, o) : { ok: true, settings: srcSt }
            if (!dr.ok) return dr
            var dsc = sizeChange(srcSt, dr.settings)
            var need = rescaleNeeded(countStateTransforms(src.state), dsc, o)
            if (need) return need
            // the copy gets its settings (and rescaled transforms) BEFORE it is
            // loaded: one switch, one rebuild
            var newState = remapClipIds(src.state)
            if (dsc && o.rescale === true) newState = rescaleStateTransforms(newState, dsc)
            var dalloc = allocTimeline()
            var dnm = (name !== undefined && name !== null && String(name).trim() !== "") ? String(name).trim() : ("Timeline " + dalloc.n)
            items.set(dalloc.id, { id: dalloc.id, name: dnm,
                                   comment: o.notes !== undefined ? String(o.notes) : (src.comment || ""),
                                   settings: dr.settings, view: defaultView(), state: newState })
            order.push(dalloc.id)
            revision++
            var ds = switchTo(dalloc.id, null)
            if (!ds.ok) return ds
            return describe(dalloc.id)
        }

        var base = newTimelineSettings()
        var cr = hasSettings ? settingsFromArgs(normalizeSettings(base), o) : { ok: true, settings: base }
        if (!cr.ok) return cr
        flushPending()
        captureActive()
        var alloc = allocTimeline()
        var nm = (name !== undefined && name !== null && String(name).trim() !== "") ? String(name).trim() : ("Timeline " + alloc.n)
        items.set(alloc.id, { id: alloc.id, name: nm, comment: o.notes !== undefined ? String(o.notes) : "",
                              settings: cr.settings, view: defaultView(),
                              state: withTrackCounts(emptyState(), nv, na) })
        order.push(alloc.id)
        revision++
        var s = switchTo(alloc.id, null)
        if (!s.ok) return s
        return describe(alloc.id)
    }

    // {ok, id, name, active, settings, trackCounts, notes} of one timeline.
    function describe(id) {
        var it = items.get(id)
        return { ok: true, id: id, name: it.name, active: id === activeId,
                 settings: normalizeSettings(it.settings), trackCounts: trackCounts(it.state), notes: it.comment || "" }
    }

    // set_timeline_settings: profile / fit / notes of ANY timeline. The active
    // one is changed live (project/* + rescale + rebuild, as Project
    // Settings' OK does); another one in the store (its stored clip
    // transforms rescaled when asked). One undo step of that timeline.
    function setSettings(id, a) {
        a = a || {}
        if (notOwn(id)) return notOwn(id)
        if (!items.has(id))
            return { ok: false, code: "not_found", message: "unknown timelineId " + id + " (known: " + order.join(", ") + ")" }
        var isActive = id === activeId
        if (isActive) {
            if (busy()) return { ok: false, code: "busy", message: "the timeline is busy (a drag/trim/edit is in progress)" }
            flushPending()
            captureActive()
        }
        var it = items.get(id)
        var cur = isActive ? liveSettings() : normalizeSettings(it.settings)
        var hasClips = !!(it.state && it.state.clips && it.state.clips.length > 0)
        if (a.auto === true && hasClips)
            return bad("auto: true is only for a timeline without clips (Automatic takes the first clip's size and rate).")
        var r = settingsFromArgs(normalizeSettings(cur), a)
        if (!r.ok) return r
        var next = r.settings
        var sc = sizeChange(cur, next)
        var p = timelinePanel()
        // Timelines inside each other share one size and rate: all or none.
        var ties = (a.width !== undefined || a.fps !== undefined) && !a.partOfGroup ? connectedTimelines(id) : []
        var before = Nested.canvasOf(cur), after = Nested.canvasOf(next)
        if (ties.length > 0 && before && after && !Nested.sameCanvas(before, after)) {
            var names = ties.map(function(x) { return items.get(x).name })
            var foreign = ties.filter(function(x) { return items.get(x).linked })
            if (foreign.length > 0) return bad("This timeline is tied to a timeline of another project, which cannot be changed here. " + notOwn(foreign[0]).message)
            if (a.connected !== true)
                return { ok: false, code: "connected_timelines", timelines: names,
                         message: "This timeline is tied to " + names.join(", ") + " (one is inside the other); they must have the same"
                                  + " size and frame rate. Pass connected: true to change all of them." }
            if (busy()) return { ok: false, code: "busy", message: "the timeline is busy (a drag/trim/edit is in progress)" }
            var withTransforms = 0
            ties.concat([id]).forEach(function(x) { withTransforms += countStateTransforms(items.get(x).state) })
            var ask = rescaleNeeded(withTransforms, sc, a)
            if (ask) return ask
            a = Object.assign({}, a, { group: newStepGroup() })
            for (var t = 0; t < ties.length; t++) {
                var part = { partOfGroup: true, group: a.group, rescale: a.rescale === true }
                if (a.width !== undefined) { part.width = a.width; part.height = a.height }
                if (a.fps !== undefined) part.fps = a.fps
                var pr = setSettings(ties[t], part)
                if (!pr.ok) return pr
            }
        }
        var transforms = isActive ? (p && p.countTransformClips ? p.countTransformClips() : 0) : countStateTransforms(it.state)
        var need = rescaleNeeded(transforms, sc, a)
        if (need) return need
        var doRescale = !!(sc && a.rescale === true && transforms > 0)
        var profileChanged = String(cur.width) !== String(next.width) || String(cur.height) !== String(next.height)
                             || String(cur.fps) !== String(next.fps)
        var rescaled = 0

        if (a.notes !== undefined) it.comment = String(a.notes)
        pushSettingsStep(id, cur, next, doRescale ? sc : null, a.group)
        if (!isActive) {
            if (doRescale) { it.state = rescaleStateTransforms(it.state, sc); rescaled = transforms }
            it.settings = next
            items.set(id, it)
            revision++
        } else {
            items.set(id, it)
            applySettingsToProject(next)
            syncActiveSettings()
            if (profileChanged) {
                if (doRescale && p && p.rescaleClipTransforms)
                    rescaled = p.rescaleClipTransforms(sc.oldW, sc.oldH, sc.newW, sc.newH)
                // as main.qml after Project Settings' OK: changed effects make
                // setClips() rebuild with the new canvas caps; otherwise force it
                if (rescaled > 0 && workspace && workspace.updateTimelineEngine) workspace.updateTimelineEngine()
                else if (timelineEngine()) timelineEngine().reloadAssets()
                activeProfileChanged()
            }
            revision++
        }
        var d = describe(id)
        d.rescaledClips = rescaled
        d.profileChanged = profileChanged
        return d
    }

    function renameTimelineJson(id, name) {
        return JSON.stringify(rename(id, name))
    }

    function deleteTimelineJson(id) {
        return JSON.stringify(remove(id))
    }
}
