import QtQuick
import VideoEditor 1.0
import "PushPlanner.js" as Planner

// The in-app clipboard: clips, a Project Bin item, one effect or keyframes
// (the colour grade has its own, GradeOps), and the one place that decides what
// the cut / copy / paste keys, buttons and menu items act on: the area clicked
// last (copy and cut), the clipboard's content (paste). Held as JSON text; it
// survives a timeline switch and is emptied with the project.
QtObject {
    id: clipboard

    property var timeline: null

    // {kind: "clips", clips, primary, primaryTrack, width, height}
    // | {kind: "bin", item}   (item = what the Project Bin drag carries)
    // | {kind: "effect", effect, media}
    // | {kind: "keyframes", type, param, keys: [{t, v}]}
    property string json: ""
    readonly property var content: json === "" ? null : JSON.parse(json)
    readonly property bool hasClips: !!content && content.kind === "clips"

    // The area clicked last: "timeline" | "stack" | "keyframes" | "bin".
    property string area: "timeline"
    property string stackEffectId: ""       // the effect card clicked last
    // The keyframe editor clicked last and its selected keyframes (by time).
    property var kfTarget: null             // {clipId, effectId, type, param}
    property var kfTimes: []
    // Colour workspace: the keys act on the grade (GradeOps).
    property var colourOps: null
    property bool colourMode: false

    function clear() {
        json = ""
        area = "timeline"
        stackEffectId = ""
        kfTarget = null
        kfTimes = []
    }

    // ---- what the keys act on ----------------------------------------
    readonly property string selectedNow: timeline ? selectedClip() : ""     // once for all the bindings on can()
    function selectedClip() {
        var id = timeline.selectedClipId
        return id !== "" && timeline.findClipRowById(id) >= 0 ? id : ""
    }
    function colourTargets() {
        var ids = timeline.selectedClipIds.length ? timeline.selectedClipIds : [timeline.selectedClipId]
        return ids.filter(function(id) { return id !== "" && timeline.findClipRowById(id) >= 0 && !timeline.isClipLocked(id) })
    }
    function can(verb) {
        if (!timeline) return false
        // (read so that the menus and buttons follow these)
        var revision = timeline.effectsRevision
        var selected = selectedNow
        var unlocked = selected !== "" && !timeline.lockedClipIds.has(selected)
        if (colourMode) {
            if (!colourOps) return false
            if (verb === "copy") return selected !== "" && timeline.clipGrade(selected) !== null
            if (verb === "paste") return colourOps.hasClipboard && colourTargets().length > 0
            return false
        }
        switch (verb) {
        case "copy":
        case "cut":
            var cut = verb === "cut"
            if (area === "stack") return (cut ? unlocked : selected !== "") && !!stackEffect()
            if (area === "keyframes") return (cut ? unlocked : selected !== "") && selectedKeys().length > 0
            if (area === "bin") return !cut && !!binItem()
            return cut ? unlocked : selected !== ""
        case "paste":
            if (!content) return false
            if (content.kind === "effect") return unlocked
            if (content.kind === "keyframes") return unlocked && !!kfTarget && kfTarget.clipId === selected
            return true
        case "paste_attributes": return selected !== "" && hasClips
        }
        return false
    }
    function run(verb) {
        if (colourMode) {
            if (!colourOps) return
            if (verb === "copy") colourOps.copyGradeOf(selectedClip())
            else if (verb === "paste") colourOps.pasteGrade(colourTargets())
            return
        }
        if (!can(verb)) {
            // say why a key did nothing on a locked clip
            var id = selectedClip()
            if (id !== "" && timeline.isClipLocked(id) && (verb === "cut" || verb === "paste_attributes"))
                timeline.refuseLockedClip(id)
            return
        }
        switch (verb) {
        case "copy":
        case "cut":
            var isCut = verb === "cut"
            if (area === "stack") copyEffect(isCut)
            else if (area === "keyframes") copyKeys(isCut)
            else if (area === "bin") copyBinItem()
            else if (isCut) clipboard.cut()
            else copy()
            break
        case "paste":
            if (content.kind === "effect") pasteEffect()
            else if (content.kind === "keyframes") pasteKeys()
            else paste()
            break
        case "paste_attributes": timeline.openPasteAttributes(); break
        }
    }

    // ---- one effect --------------------------------------------------
    function stackEffect() {
        var id = selectedClip()
        if (id === "" || stackEffectId === "") return null
        return timeline.clipEffects(id).filter(function(e) { return e.id === stackEffectId })[0] || null
    }
    function copyEffect(cut) {
        var id = selectedClip()
        var e = stackEffect()
        if (!e) return false
        json = JSON.stringify({ kind: "effect", effect: e, media: timeline.clipMediaType(id) })
        if (cut) {
            var list = timeline.clipEffects(id).filter(function(x) { return x.id !== e.id })
            timeline.writeClipEffects(id, list, "Cut effect")
            stackEffectId = ""
        }
        Backend.logOperation(cut ? "effect_cut" : "effect_copy", { clipId: id, type: e.type })
        return true
    }
    // At the end of the stack of every selected clip of the same kind.
    function pasteEffect() {
        var data = content
        var seeds = timeline.selectedClipIds.slice()
        if (seeds.indexOf(timeline.selectedClipId) < 0) seeds.push(timeline.selectedClipId)
        var ids = timeline.unlockedClipIds(seeds).filter(function(id) { return timeline.clipMediaType(id) === data.media })
        if (!ids.length) {
            timeline.showTimelineNotice("Cannot paste: a " + data.media + " effect needs a " + data.media + " clip.")
            return false
        }
        timeline.beginUndoableEdit()
        for (var i = 0; i < ids.length; i++) {
            var copy = JSON.parse(JSON.stringify(data.effect))
            copy.id = "fx_" + Date.now() + "_" + Math.floor(Math.random() * 100000)
            timeline.setClipEffects(ids[i], timeline.clipEffects(ids[i]).concat([copy]), false)
        }
        if (timeline.updateTimelineEngine) timeline.updateTimelineEngine()
        timeline.commitUndoableEdit(ids.length > 1 ? "Paste effect (" + ids.length + " clips)" : "Paste effect")
        Backend.logOperation("effect_paste", { clipIds: ids, type: data.effect.type })
        return true
    }

    // ---- keyframes ---------------------------------------------------
    function keysOf(target) {
        if (!target || !timeline) return []
        var e = timeline.clipEffects(target.clipId).filter(function(x) { return x.id === target.effectId })[0]
        var p = e && e.params ? e.params[target.param] : null
        return p && p.kf ? p.kf : []
    }
    function isKeySelected(times, t) {
        for (var i = 0; i < times.length; i++) if (Math.abs(times[i] - t) < 1e-4) return true
        return false
    }
    function selectedKeys() {
        var id = selectedClip()
        if (!kfTarget || kfTarget.clipId !== id) return []
        var times = kfTimes
        return keysOf(kfTarget).filter(function(k) { return isKeySelected(times, k.t) })
    }
    function focusKeys(target) {
        if (!kfTarget || kfTarget.clipId !== target.clipId || kfTarget.effectId !== target.effectId
                || kfTarget.param !== target.param) {
            kfTarget = target
            kfTimes = []
        }
        area = "keyframes"
    }
    function writeKeys(value, label) {
        var p = {}
        p[kfTarget.param] = value
        timeline.healStaleUndoScope()
        return timeline.setClipEffectParams(kfTarget.clipId, kfTarget.effectId, p, label)
    }
    function deleteKeys(label) {
        var gone = selectedKeys()
        if (!gone.length) return false
        var times = kfTimes
        var rest = keysOf(kfTarget).filter(function(k) { return !isKeySelected(times, k.t) })
        kfTimes = []
        for (var i = 0; i < gone.length; i++)
            Backend.logOperation("kf_delete", { clipId: kfTarget.clipId, effectId: kfTarget.effectId, param: kfTarget.param,
                                                oldT: gone[i].t, oldV: gone[i].v, remaining: rest.length,
                                                lastKeyframe: rest.length === 0 })
        // the last one gone: the parameter is a plain number again
        if (!rest.length) return writeKeys(gone[0].v, label || "Remove animation")
        return writeKeys({ kf: rest }, label || (gone.length > 1 ? "Remove " + gone.length + " keyframes" : "Remove keyframe"))
    }
    function copyKeys(cut) {
        var keys = selectedKeys()
        if (!keys.length) return false
        json = JSON.stringify({ kind: "keyframes", type: kfTarget.type, param: kfTarget.param, keys: keys })
        Backend.logOperation(cut ? "kf_cut" : "kf_copy", { clipId: kfTarget.clipId, param: kfTarget.param, count: keys.length })
        if (cut) deleteKeys(keys.length > 1 ? "Cut " + keys.length + " keyframes" : "Cut keyframe")
        return true
    }
    // The first copied one at the playhead, the others as far behind it as before.
    function pasteKeys() {
        var data = content
        if (!kfTarget) return false
        if (kfTarget.type !== data.type || kfTarget.param !== data.param) {
            timeline.showTimelineNotice("Cannot paste: keyframes of " + data.type + " " + data.param
                                        + " do not fit " + kfTarget.type + " " + kfTarget.param + ".")
            return false
        }
        var timing = timeline.clipTiming(kfTarget.clipId)
        if (!timing) return false
        var fps = timeline.projectFps()
        var at = timeline.timelineEngine.position / 1000.0 - timing.startTime + timing.sourceOffset
        at = Math.round(at * fps) / fps
        var lo = timing.sourceOffset, hi = timing.sourceOffset + timing.durationSeconds
        var last = at + data.keys[data.keys.length - 1].t - data.keys[0].t
        if (at < lo - 0.5 / fps || last > hi + 0.5 / fps) {
            timeline.showTimelineNotice("Cannot paste: the keyframes would fall outside the clip. Move the playhead.")
            return false
        }
        var added = data.keys.map(function(k) { return { t: at + k.t - data.keys[0].t, v: k.v } })
        var times = added.map(function(k) { return k.t })
        var list = keysOf(kfTarget).filter(function(k) {
            for (var i = 0; i < times.length; i++) if (Math.abs(times[i] - k.t) < 0.5 / fps) return false
            return true
        }).concat(added)
        list.sort(function(a, b) { return a.t - b.t })
        kfTimes = times
        Backend.logOperation("kf_paste", { clipId: kfTarget.clipId, param: kfTarget.param, count: added.length })
        return writeKeys({ kf: list }, added.length > 1 ? "Paste " + added.length + " keyframes" : "Paste keyframe")
    }

    // ---- a Project Bin item ------------------------------------------
    function binItem() {
        var id = Backend.selectedProjectBinItemId
        var m = Backend.projectBinModel
        if (!id) return null
        var idx = m.indexFromItemId(id)
        if (idx.valid && m.data(idx, ProjectBinModel.TypeRole) === "timeline"
                && m.data(idx, ProjectBinModel.ClipRefRole).clipId === undefined)
            return { itemId: id, clipKind: "timeline", timelineRef: m.data(idx, ProjectBinModel.ClipRefRole).timelineId }
        if (!idx.valid || m.data(idx, ProjectBinModel.IsFolderRole) || m.data(idx, ProjectBinModel.PseudoRole)) return null
        var title = m.data(idx, ProjectBinModel.TypeRole) === "title"
        return { itemId: id, itemName: m.data(idx, ProjectBinModel.NameRole), itemPath: m.data(idx, ProjectBinModel.PathRole),
                 clipKind: title ? "title" : "", titleParams: m.data(idx, ProjectBinModel.TitleParamsRole) || "",
                 duration: m.data(idx, ProjectBinModel.DurationRole) || "00:00:05.00" }
    }
    function copyBinItem() {
        var item = binItem()
        if (!item) return false
        json = JSON.stringify({ kind: "bin", item: item })
        Backend.logOperation("bin_copy", { itemId: item.itemId })
        return true
    }
    // Paste of a bin item: placed at the playhead on the active track, by the
    // paste rules.
    function placeBinItem(item) {
        var m = Backend.projectBinModel
        var nested = null
        if (item.clipKind === "timeline") {
            nested = timeline.workspace.timelineStore.nestedPlacement(item.timelineRef)
            if (!nested.ok) {
                timeline.showTimelineNotice("Cannot paste: " + nested.reason)
                return false
            }
        } else if (!m.indexFromItemId(item.itemId).valid) {
            timeline.showTimelineNotice("Cannot paste: the item is no longer in the Project Bin.")
            return false
        }
        var title = item.clipKind === "title"
        var hasVideo = nested ? nested.clip.hasVideo : title || m.itemHasVideo(item.itemId)
        var hasAudio = nested ? nested.clip.hasAudio : !title && m.itemHasAudio(item.itemId)
        var trackId = (hasVideo ? "V" : "A") + trackNumber(timeline.activeTrackId)
        if (timeline.getTrackIndexFromId(trackId) < 0) {
            timeline.showTimelineNotice("Cannot paste: track " + trackId + " does not exist.")
            return false
        }
        var audioTrackId = hasVideo && hasAudio ? (timeline.getCorrespondingAudioTrack(trackId) || "") : ""
        var tracks = audioTrackId !== "" ? [trackId, audioTrackId] : [trackId]
        var length = nested ? nested.clip.durationSeconds : timeline.durationToSeconds(item.duration)
        var plan = planAtPlayhead(tracks, length)
        if (!plan) return false
        var at = plan.start
        var res = placeWithPlan(nested ? Object.assign(nested.clip, {
            videoTrackId: trackId, audioTrackId: audioTrackId, startTime: at, logKind: "drop"
        }) : {
            sourceItemId: item.itemId, itemName: item.itemName, itemPath: item.itemPath,
            clipKind: item.clipKind, titleParams: item.titleParams,
            videoTrackId: trackId, audioTrackId: audioTrackId, startTime: at,
            durationSeconds: length, sourceOffset: 0, hasAudio: hasAudio, hasVideo: hasVideo, logKind: "drop"
        }, plan, "Paste clip")
        var ids = [res.videoClipId, res.audioClipId].filter(function(x) { return x !== "" })
        if (!ids.length) return false
        timeline.selectedClipIds = ids
        timeline.selectedClipId = ids[0]
        timeline.selectionAnchorClipId = ids[0]
        timeline.clipSelectionTouched()
        if (timeline.timelineEngine) timeline.timelineEngine.seek(Math.round((at + length) * 1000))
        return true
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
    function placeWithPlan(o, plan, label) {
        timeline.beginUndoableEdit()
        applyShifts(plan)
        o.deferEngine = true
        var res = timeline.placeBinClip(o)
        if (timeline.updateTimelineEngine) timeline.updateTimelineEngine()
        Qt.callLater(timeline.checkAllClipNeighbors)
        timeline.commitUndoableEdit(label || "Add clip")
        return res
    }

    function playheadSeconds() {
        var t = timeline.timelineEngine ? timeline.timelineEngine.position / 1000.0 : 0
        var fps = timeline.projectFps()
        return Math.round(t * fps) / fps
    }

    // The plan for a new clip of `length` seconds on `tracks` at the playhead,
    // plan.start = where it goes; null = refused (the notice is shown).
    function planAtPlayhead(tracks, length) {
        for (var i = 0; i < tracks.length; i++)
            if (timeline.refuseLockedTrack(tracks[i])) return null
        function piecesAt(t) { return tracks.map(function(id) { return { trackId: id, start: t, end: t + length } }) }
        var at = playheadSeconds()
        var plan = planFor(piecesAt(at))
        var end = plan.ok ? -1 : atEndInstead(at)
        if (end >= 0) {
            var atEnd = planFor(piecesAt(end))
            if (atEnd.ok) { plan = atEnd; at = end }
        }
        if (!plan.ok) {
            timeline.showTimelineNotice(plan.reason)
            return null
        }
        plan.start = at + plan.offset
        return plan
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
        if (data.kind === "bin") return placeBinItem(data.item)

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

        // timelines among them: no circle, the same size and rate
        var inner = []
        recs.forEach(function(x) { if (x.clipKind === "timeline" && inner.indexOf(x.timelineRef) < 0) inner.push(x.timelineRef) })
        var refused = inner.length > 0 ? store.prepareNesting(inner) : ""
        if (refused !== "") {
            timeline.showTimelineNotice("Cannot paste: " + refused)
            Backend.logOperation("clip_paste_refused", { at: at, reason: refused })
            return false
        }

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
