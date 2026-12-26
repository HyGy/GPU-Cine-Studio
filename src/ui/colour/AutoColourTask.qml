import QtQuick
import VideoEditor 1.0
import "GradeGraph.js" as GG

// The automatic colour of the A button for any clip, whatever tab is open
// (StudioCommands.qml: the AI tool auto_colour). In turns: the clip's frame is
// shown and the input picture of the node taken, the playhead goes back, the
// model runs, then apply() writes the LUT as one undo step. One at a time.
Item {
    id: task

    property var timelinePanel: null
    property var timelineEngine: null
    property var ops: GradeOps { timelinePanel: task.timelinePanel }
    signal pictureTaken()               // the node picture (Matte) is free again

    property string state_: ""          // "" | "picture" | "model" | "ready" | "failed"
    property var job: null

    function no(code, message) { return { error: { code: code, message: message } } }
    function fail(code, message) { state_ = "failed"; job.failure = no(code, message) }

    // The node the LUT goes before, and the automatic one that has it already:
    // {node, auto} ("" = a grade without nodes) or {why}.
    function target(g, nodeId) {
        if (!g || g.nodes.length === 0) return nodeId ? { why: "The clip has no node " + nodeId + "." } : { node: "", auto: "" }
        if (g.enabled === false) return { why: "The clip's grade is switched off." }
        if (!nodeId) {
            var first = GG.links(g).filter(function(l) { return l.from === "src" })
            if (first.length !== 1) return { why: "The clip's picture goes to several nodes: say which one with nodeId." }
            nodeId = first[0].to
        }
        var n = GG.nodeById(g, nodeId)
        if (!n) return { why: "The clip has no node " + nodeId + "." }
        if (ops.isAutoNode(n)) return { node: n.id, auto: n.id }
        if (n.type !== "corrector" || n.locked) return { why: "Node " + nodeId + " is not a corrector node, or it is locked." }
        return { node: n.id, auto: ops.autoNodeBefore(n.id) }
    }

    function start(o) {
        if (state_ === "picture" || state_ === "model" || AutoColour.busy) return no("busy", "The automatic colour is working already, try again.")
        var row = timelinePanel.findClipRowById(o.clipId)
        if (row < 0) return no("not_found", "No clip " + o.clipId + ".")
        var c = timelinePanel.clipsModel.get(row)
        if (!c.clipKind && !c.hasVideo) return no("invalid_argument", "The clip has no picture.")
        if (timelinePanel.lockedClipIds.has(o.clipId)) return no("track_locked", "The clip is on a locked track.")
        var m = AutoColour.methods.filter(function(x) { return x.id === o.method })[0]
        if (!m) return no("invalid_argument", "Unknown method.")
        if (!m.ready) return no("conflict", "The model of " + m.name + " (" + m.model + ") is not downloaded: manage_ai_model asks the user.")
        if (timelineEngine.playing) return no("busy", "The timeline is playing, try again.")
        var t = timelinePanel.clipTiming(o.clipId), now = timelineEngine.position / 1000
        var inside = function(s) { return s >= t.startTime - 0.0005 && s < t.startTime + t.durationSeconds }
        if (o.time_s !== undefined && !inside(o.time_s))
            return no("invalid_argument", "time_s is not in the clip: " + t.startTime + " - " + (t.startTime + t.durationSeconds) + ".")
        ops.clipId = o.clipId
        var g = ops.grade(), at = target(g, o.nodeId || "")
        if (at.why) return no("invalid_argument", at.why)
        var look = o.time_s !== undefined ? o.time_s : inside(now) ? now : t.startTime + t.durationSeconds / 2
        job = { clipId: o.clipId, name: c.itemName, method: m, at: at, probe: at.auto || at.node || "n1", time: look,
                back: Math.abs(look - now) > 0.0005 ? timelineEngine.position : -1, began: Date.now(), asked: 0, failure: null, result: null }
        Matte.setProbe("", "")
        if (at.node === "") {
            // No node yet to take the picture of: the engine gets one for that long, the clip itself does not.
            var was = c.effects, look1 = { id: "grade", type: "grade", enabled: true, nodes: [] }
            GG.addSerial(look1, "", "corrector")
            job.probe = look1.nodes[0].id
            timelinePanel.clipsModel.setProperty(row, "effects", JSON.stringify(timelinePanel.withGrade(timelinePanel.clipEffects(o.clipId), look1)))
            timelinePanel.updateTimelineEngine()
            timelinePanel.clipsModel.setProperty(row, "effects", was)
        }
        if (job.back >= 0) timelineEngine.seek(Math.round(look * 1000), false)
        state_ = "picture"
        return { started: true }
    }

    function endPicture() {
        Matte.setProbe("", "")
        if (job.at.node === "") timelinePanel.updateTimelineEngine()
        if (job.back >= 0) timelineEngine.seek(job.back, false)
        pictureTaken()
    }

    Timer {
        interval: 50; repeat: true
        running: task.state_ === "picture"
        onTriggered: {
            var j = task.job, now = Date.now()
            if (task.timelineEngine.playing) { task.fail("busy", "The timeline was started meanwhile."); task.endPicture(); return }
            if (now - j.began > 15000) { task.fail("engine_error", "There is no picture of this clip. Is its track hidden?"); task.endPicture(); return }
            if (!task.timelineEngine.previewSettled()) return
            if (j.asked === 0 || now - j.asked > 1500) {        // again: the clip may have been built anew
                j.asked = now
                Matte.setProbe("", "")
                Matte.setProbe(j.clipId, j.probe)
                return
            }
            if (!(Matte.sample(0.5, 0.5, 0).ok && Matte.usingProbe())) return
            task.state_ = "model"
            AutoColour.run(j.method.id, j.name, function(r) {       // takes the picture at once
                if (task.job !== j || task.state_ !== "model") return
                if (!r.ok) { task.fail("engine_error", r.message); return }
                j.result = r
                task.state_ = "ready"
            })
            task.endPicture()
        }
    }

    // {working: true} | an error | the result, once: the LUT is on its node then.
    function apply() {
        if (state_ === "picture" || state_ === "model") return { working: true }
        var j = job, was = state_
        state_ = ""; job = null
        if (!j) return no("not_found", "Nothing was started.")
        if (was === "failed") return j.failure
        var r = j.result, gone = "The LUT is in the list (list_luts, " + r.id + "), but it was not put on the clip: "
        ops.clipId = j.clipId
        var at = timelinePanel.findClipRowById(j.clipId) < 0 ? { why: "the clip is gone." }
               : timelinePanel.lockedClipIds.has(j.clipId) ? { why: "its track is locked." } : target(ops.grade(), j.at.node)
        if (at.why) return no("conflict", gone + at.why)
        if (!ops.putAutoLut(at.node, at.auto, r.file, j.method.name)) return no("conflict", gone + ops.lastError)
        var out = { clipId: j.clipId, nodeId: ops.autoNodeWith(r.file), method: j.method.id, lutId: r.id, lutName: r.name, file: r.file, time_s: j.time }
        if (j.method.credit) out.credit = j.method.credit
        if (r.note) out.note = r.note
        return out
    }
}
