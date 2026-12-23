import QtQuick
import VideoEditor 1.0
import "PushPlanner.js" as Planner

// The in-app clipboard of timeline clips: Copy / Cut / Paste, Paste
// Attributes, and the one place that decides what the cut / copy / paste keys,
// buttons and menu items act on. Held as JSON text; it survives a timeline
// switch and is emptied with the project.
QtObject {
    id: clipboard

    property var timeline: null

    // {kind: "clips", clips, primary, primaryTrack, width, height}
    // | {kind: "bin", item}   (item = the Project Bin drag payload)
    property string json: ""
    readonly property var content: json === "" ? null : JSON.parse(json)
    readonly property bool hasClips: !!content && content.kind === "clips"

    function clear() { json = "" }

    // ---- what the keys act on ----------------------------------------
    function can(verb) {
        if (!timeline) return false
        var selected = timeline.selectedClipId !== "" && timeline.findClipRowById(timeline.selectedClipId) >= 0
        switch (verb) {
        case "copy": return selected
        case "cut": return selected && timeline.lockRevision >= 0 && !timeline.isClipLocked(timeline.selectedClipId)
        case "paste": return json !== ""
        case "paste_attributes": return selected && hasClips
        }
        return false
    }
    function run(verb) {
        if (!can(verb)) return
        switch (verb) {
        case "copy": copy(); break
        case "cut": cut(); break
        case "paste": paste(); break
        case "paste_attributes": timeline.openPasteAttributes(); break
        }
    }

    // ---- copy --------------------------------------------------------
    // The selected clips and their linked partners.
    function selectedWithPartners() {
        var seeds = timeline.selectedClipIds.slice()
        if (timeline.selectedClipId !== "" && seeds.indexOf(timeline.selectedClipId) < 0) seeds.push(timeline.selectedClipId)
        var ids = []
        var seen = new Set()
        function add(id) {
            if (!seen.has(id) && timeline.findClipRowById(id) >= 0) { seen.add(id); ids.push(id) }
        }
        for (var i = 0; i < seeds.length; i++) {
            add(seeds[i])
            var partner = timeline.getLinkedClipId(seeds[i])
            if (partner) add(partner)
        }
        return ids
    }

    // The clipboard content for `ids`, the timeline untouched.
    function capture(ids) {
        var model = timeline.clipsModel
        var set = new Set(ids)
        var recs = new Map()
        var i
        for (i = 0; i < ids.length; i++)
            recs.set(ids[i], timeline.clipRecord(model.get(timeline.findClipRowById(ids[i]))))

        // A transition with only one of its clips copied: that clip gets the
        // range removeTransition() would give it (both trimmed to the cut).
        var tails = []   // [record of A, cut point], applied after the heads
        for (i = 0; i < model.count; i++) {
            var a = model.get(i)
            if (!a.hasTransition) continue
            var hasA = set.has(a.clipId), hasB = set.has(a.transitionOriginalBId)
            if (hasA === hasB) continue
            var bRow = timeline.findClipRowById(a.transitionOriginalBId)
            if (bRow < 0) continue
            var b = model.get(bRow)
            var d = a.transitionDuration || 0
            var cut = a.transitionCutOffset !== undefined ? a.transitionCutOffset : d / 2.0
            var C = b.startTime + cut
            if (hasA) {
                tails.push([recs.get(a.clipId), C])
            } else {
                var rb = recs.get(b.clipId)
                var bEnd = rb.startTime + rb.durationSeconds
                if ((b.clipKind || "") !== "title" && timeline.sourceLengthOf(b) !== Infinity)
                    rb.sourceOffset = Math.max(0, rb.sourceOffset + (C - rb.startTime))
                rb.startTime = C
                rb.durationSeconds = bEnd - C
            }
        }
        for (i = 0; i < tails.length; i++) {
            var ra = tails[i][0]
            ra.durationSeconds = tails[i][1] - ra.startTime
            ra.hasTransition = false
            ra.transitionType = ""
            ra.transitionAudioTrimA = 0
            delete ra.transitionBorder
            delete ra.transitionInvert
        }

        var list = []
        var base = Infinity
        recs.forEach(function(r) { list.push(r); base = Math.min(base, r.startTime) })
        for (i = 0; i < list.length; i++) {
            list[i].startTime -= base
            if (list[i].hasTransition) list[i].transitionOriginalStartB -= base
            if (list[i].isLinked && !set.has(list[i].linkedClipId)) {
                list[i].isLinked = false
                list[i].linkedClipId = ""
                list[i].linkGroupId = ""
            }
        }
        var primary = set.has(timeline.selectedClipId) ? timeline.selectedClipId : list[0].clipId
        var cv = timeline.projectCanvasSize()
        return { kind: "clips", clips: list, primary: primary, primaryTrack: recs.get(primary).trackId,
                 width: cv ? cv.w : 0, height: cv ? cv.h : 0 }
    }

    // A linked pair counts as one clip in the undo labels.
    function countOf(records) {
        var n = 0
        var seen = new Set()
        for (var i = 0; i < records.length; i++) {
            if (!seen.has(records[i].linkedClipId)) n++
            seen.add(records[i].clipId)
        }
        return n
    }
    function stepLabel(verb, n) { return n > 1 ? verb + " " + n + " clips" : verb + " clip" }

    function copy() {
        var ids = selectedWithPartners()
        if (!ids.length) return false
        var data = capture(ids)
        json = JSON.stringify(data)
        Backend.logOperation("clip_copy", { clipIds: ids })
        return true
    }

    // Copy + the delete path (the Ripple switches decide about the gap).
    function cut() {
        var ids = selectedWithPartners()
        if (!ids.length) return false
        ids = timeline.unlockedClipIds(ids)
        if (!ids.length) return false
        var data = capture(ids)
        timeline.beginUndoableEdit()
        var r = timeline.deleteClipsById(ids, true)
        if (r !== true) {
            // refused (all-tracks ripple blocked): nothing is cut
            var before = timeline.undoPendingBefore
            timeline.abortUndoableEdit()
            if (r === "blocked") timeline.restoreTimelineState(before)
            return false
        }
        timeline.commitUndoableEdit(stepLabel("Cut", countOf(data.clips)))
        json = JSON.stringify(data)
        Backend.logOperation("clip_cut", { clipIds: ids })
        return true
    }

    // ---- paste -------------------------------------------------------
    function trackNumber(trackId) { return parseInt(trackId.substring(1)) }

    function planClips() { return timeline.clipsArray() }
    function lockedTrackIds() {
        return timeline.tracksArray().filter(function(t) { return t.locked }).map(function(t) { return t.trackId })
    }
    function planFor(pieces) {
        return Planner.plan(pieces, planClips(), lockedTrackIds(), timeline.activePushMode, timeline.projectFps())
    }

    // Moves what the plan says (inside the caller's undo step).
    function applyShifts(plan) {
        var model = timeline.clipsModel
        plan.shifts.forEach(function(d, clipId) {
            var row = timeline.findClipRowById(clipId)
            if (row < 0 || !d) return
            var c = model.get(row)
            model.setProperty(row, "startTime", c.startTime + d)
            if (c.hasTransition && c.transitionOriginalStartB)
                model.setProperty(row, "transitionOriginalStartB", c.transitionOriginalStartB + d)
        })
    }

    // A Project Bin placement that needs Push: the shifts and the new clip
    // are ONE undo step. `o` as for TimelinePanel.placeBinClip().
    function placeWithPlan(o, plan) {
        timeline.beginUndoableEdit()
        applyShifts(plan)
        o.deferEngine = true
        var res = timeline.placeBinClip(o)
        if (timeline.updateTimelineEngine) timeline.updateTimelineEngine()
        Qt.callLater(timeline.checkAllClipNeighbors)
        timeline.commitUndoableEdit("Add clip")
        return res
    }

    function playheadSeconds() {
        var t = timeline.timelineEngine ? timeline.timelineEngine.position / 1000.0 : 0
        var fps = timeline.projectFps()
        return Math.round(t * fps) / fps
    }

    function timelineEnd() {
        var model = timeline.clipsModel
        var end = 0
        for (var i = 0; i < model.count; i++) end = Math.max(end, model.get(i).startTime + model.get(i).durationSeconds)
        return end
    }
    // The engine stops the playhead one frame before the end of the timeline:
    // there is no position "after the last clip". So a playhead parked on the
    // last frame, where nothing fits, means that end.
    function atEndInstead(at) {
        var end = timelineEnd()
        return at < end && at >= end - 1.5 / timeline.projectFps() ? end : -1
    }

    function paste() {
        var data = content
        if (!data) return false
        if (data.kind === "bin") return timeline.placeBinItem(data.item, playheadSeconds())

        // The primary clip's track goes to the active one, the others keep
        // their distance from it (same-numbered track across types).
        var delta = trackNumber(timeline.activeTrackId) - trackNumber(data.primaryTrack)
        var recs = JSON.parse(JSON.stringify(data.clips))
        var primaryIndex = 0
        var i
        for (i = 0; i < recs.length; i++) {
            if (recs[i].clipId === data.primary) primaryIndex = i
            var tid = recs[i].trackId.substring(0, 1) + (trackNumber(recs[i].trackId) + delta)
            if (timeline.getTrackIndexFromId(tid) < 0) {
                timeline.showTimelineNotice("Cannot paste: track " + tid + " does not exist.")
                return false
            }
            recs[i].trackId = tid
        }

        // New clip and link group ids; another canvas size: the transforms follow.
        var store = timeline.workspace.timelineStore
        var st = store.remapClipIds({ clips: recs })
        var cv = timeline.projectCanvasSize()
        if (cv && data.width > 0 && (cv.w !== data.width || cv.h !== data.height))
            st = store.rescaleStateTransforms(st, { oldW: data.width, oldH: data.height, newW: cv.w, newH: cv.h })
        recs = st.clips
        var primaryId = recs[primaryIndex].clipId

        // Whatever is tied to a locked track (by a link or a transition) is left out.
        var skip = new Set()
        var lockedTrack = ""
        for (i = 0; i < recs.length; i++)
            if (timeline.isTrackLocked(recs[i].trackId)) { skip.add(recs[i].clipId); lockedTrack = recs[i].trackId }
        for (var grew = skip.size > 0; grew; ) {
            grew = false
            for (i = 0; i < recs.length; i++) {
                var r = recs[i]
                var tied = [r.isLinked ? r.linkedClipId : "", r.hasTransition ? r.transitionOriginalBId : ""]
                for (var k = 0; k < tied.length; k++) {
                    if (!tied[k] || skip.has(r.clipId) === skip.has(tied[k])) continue
                    skip.add(r.clipId)
                    skip.add(tied[k])
                    grew = true
                }
            }
        }
        recs = recs.filter(function(x) { return !skip.has(x.clipId) })
        if (!recs.length) { timeline.lockedNotice(lockedTrack); return false }

        var at = playheadSeconds()
        function piecesAt(t) {
            return recs.map(function(x) {
                return { trackId: x.trackId, start: t + x.startTime, end: t + x.startTime + x.durationSeconds }
            })
        }
        var plan = planFor(piecesAt(at))
        var end0 = plan.ok ? -1 : atEndInstead(at)
        if (end0 >= 0) {
            var atEnd = planFor(piecesAt(end0))
            if (atEnd.ok) { plan = atEnd; at = end0 }
        }
        if (!plan.ok) {
            timeline.showTimelineNotice(plan.reason)
            Backend.logOperation("clip_paste_refused", { at: at, reason: plan.reason })
            return false
        }
        at += plan.offset

        timeline.beginUndoableEdit()
        applyShifts(plan)
        var ids = []
        var end = 0
        for (i = 0; i < recs.length; i++) {
            var c = recs[i]
            c.startTime += at
            if (c.hasTransition) c.transitionOriginalStartB += at
            c.transitionBorder = c.transitionBorder || 0
            c.transitionInvert = c.transitionInvert || false
            timeline.clipsModel.append(c)
            ids.push(c.clipId)
            end = Math.max(end, c.startTime + c.durationSeconds)
        }
        timeline.effectsRevision++
        timeline.titleParamsRevision++
        if (timeline.updateTimelineEngine) timeline.updateTimelineEngine()
        Qt.callLater(timeline.checkAllClipNeighbors)
        timeline.selectedClipIds = ids
        timeline.selectedClipId = ids.indexOf(primaryId) >= 0 ? primaryId : ids[0]
        timeline.selectionAnchorClipId = timeline.selectedClipId
        timeline.clipSelectionTouched()
        timeline.commitUndoableEdit(stepLabel("Paste", countOf(recs)))
        // after the rebuild: the end may lie past the old timeline's end
        if (timeline.timelineEngine) timeline.timelineEngine.seek(Math.round(end * 1000))
        Backend.logOperation("clip_paste", { at: at, clipIds: ids, shift: plan.shift })
        return true
    }

    // ---- paste attributes --------------------------------------------
    readonly property var attributeGroups: [
        { key: "transform", label: "Position / Zoom" },
        { key: "grade", label: "Colour grade" },
        { key: "volume", label: "Volume and fades" },
        { key: "other", label: "Other effects" }
    ]
    function groupOf(type) {
        if (type === "transform" || type === "grade") return type
        return (type === "volume" || type === "fade") ? "volume" : "other"
    }
    function parseEffects(raw) {
        if (!raw) return []
        try { return JSON.parse(raw) } catch (e) { return [] }
    }
    // The copied clip the attributes come from: {video: [effects], audio: [effects]}
    // (a linked pair gives both).
    function attributeSource() {
        if (!hasClips) return { video: [], audio: [] }
        var recs = content.clips
        var primary = recs.filter(function(r) { return r.clipId === content.primary })[0] || recs[0]
        function half(prefix) {
            if (primary.trackId.startsWith(prefix)) return primary
            var p = recs.filter(function(r) { return r.clipId === primary.linkedClipId })[0]
            return p || recs.filter(function(r) { return r.trackId.startsWith(prefix) })[0]
        }
        var v = half("V"), a = half("A")
        return { video: v && v.trackId.startsWith("V") ? parseEffects(v.effects) : [],
                 audio: a && a.trackId.startsWith("A") ? parseEffects(a.effects) : [] }
    }
    // {key: true} for every group the copied clip has.
    function availableGroups() {
        var src = attributeSource()
        var out = ({})
        src.video.concat(src.audio).forEach(function(e) { out[groupOf(e.type)] = true })
        return out
    }

    // Each chosen group replaces that group on every selected clip.
    function pasteAttributes(keys) {
        var ids = selectedWithPartners()
        ids = timeline.unlockedClipIds(ids)
        if (!ids.length || !hasClips || !keys.length) return false
        var src = attributeSource()
        var changed = 0
        timeline.beginUndoableEdit()
        for (var i = 0; i < ids.length; i++) {
            var from = timeline.clipMediaType(ids[i]) === "audio" ? src.audio : src.video
            var row = timeline.findClipRowById(ids[i])
            var raw = timeline.clipsModel.get(row).effects || ""
            var list = timeline.clipEffects(ids[i])
            var grade = timeline.clipGrade(ids[i])
            for (var k = 0; k < keys.length; k++) {
                var group = from.filter(function(e) { return groupOf(e.type) === keys[k] })
                if (!group.length) continue
                if (keys[k] === "grade") { grade = JSON.parse(JSON.stringify(group[0])); continue }
                var at = list.findIndex(function(e) { return groupOf(e.type) === keys[k] })
                list = list.filter(function(e) { return groupOf(e.type) !== keys[k] })
                var copies = JSON.parse(JSON.stringify(group)).map(function(e) {
                    e.id = "fx_" + Date.now() + "_" + Math.floor(Math.random() * 100000)
                    return e
                })
                list.splice.apply(list, [at < 0 ? list.length : at, 0].concat(copies))
            }
            var next = JSON.stringify(timeline.withGrade(list, grade))
            if (next === raw || (raw === "" && next === "[]")) continue
            timeline.clipsModel.setProperty(row, "effects", next)
            changed++
        }
        if (!changed) { timeline.abortUndoableEdit(); return false }
        timeline.effectsRevision++
        if (timeline.updateTimelineEngine) timeline.updateTimelineEngine()
        timeline.commitUndoableEdit("Paste attributes")
        Backend.logOperation("clip_paste_attributes", { clipIds: ids, groups: keys })
        return true
    }
}
