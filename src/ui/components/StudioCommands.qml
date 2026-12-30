import QtQuick
import VideoEditor 1.0

// What the AI tools of StudioTools.cpp do outside the timeline, through
// main.qml's studioCommand(): one object in, one out; { error: { code, message
// [, details] } } = nothing was done. The Render page itself makes the renders,
// so the user sees there what was asked for; AI models are downloaded and
// deleted by the user's own click only.
QtObject {
    id: root
    property var render: null           // RenderWorkspace
    property var settings: null         // SettingsDialog
    property var autoTask: null         // AutoColourTask
    property var trackTask: null        // WindowTrackTask
    property var objects: null          // ObjectCommands
    property var project: null          // ProjectCommands
    property var projectJson: null      // function: the project as it is now, a string

    function no(code, message, details) { return { error: details ? { code: code, message: message, details: details } : { code: code, message: message } } }
    function rows() {
        var m = render.jobsPanel.jobsModel, out = []
        for (var i = 0; i < m.count; i++) {
            var j = m.get(i), o = { jobId: j.jobId, state: j.active ? (j.running ? "rendering" : "queued") : j.status === "Finished" ? "finished" : j.status === "Cancelled" ? "cancelled" : "failed",
                                    path: j.path + "/" + j.filename, timeline: j.timelineName, progress: Math.round(j.progress), codec: j.codec, resolution: j.resolution, framerate: j.fps, device: j.deviceName }
            if (o.state === "rendering") o.fps = Math.round(j.avgFps * 10) / 10
            if (o.state === "failed") o.message = j.status.replace(/^Error: /, "")
            if (o.state === "finished") { o.bytes = j.fileSize; o.took_s = Math.round((j.endTime - j.startTime) / 100) / 10 }
            out.push(o)
        }
        return out
    }
    function lutUsed(l) {
        var p = JSON.parse(projectJson())
        delete p.luts
        return JSON.stringify(p).indexOf(l.file) >= 0
    }
    function aboutLut(l) { var o = { lutId: l.id, name: l.name, file: l.file, size: l.size, created: l.created }; if (l.method) o.madeBy = l.method; if (l.missing) o.missing = true; return o }
    function aboutModel(m) {
        var o = { modelId: m.modelId, name: m.info.name, task: m.info.task, state: m.state, licence: m.info.licence, device: m.device || "all" }
        if (m.info.language) o.language = m.info.language
        if (m.state !== "ready") o.downloadSize = m.downloadSize
        if (m.state === "downloading" || m.state === "checking") { o.progress = Math.round(m.progress * 100); if (m.waiting) o.waiting = true }
        if (m.error !== "") o.message = m.error
        return o
    }

    function run(o) {
        if (project && project.has(o.do)) return project.run(o)
        if (/^render/.test(o.do) && !render) return no("busy", "The Render page is still loading, try again.")
        var page = render ? render.settingsPanel : null, r, i
        switch (o.do) {
        case "renderSettings":
            page.wanted = true
            return page.settingsForAi()
        case "renderStart":
            page.wanted = true
            return page.startForAi(o)
        case "renderJobs":
            r = rows().filter(function(j) { return o.jobId === undefined || j.jobId === o.jobId })
            if (o.jobId !== undefined && r.length === 0) return no("not_found", "No render " + o.jobId + ".")
            return { jobs: r, active: r.filter(function(j) { return j.state === "rendering" || j.state === "queued" }).length }
        case "renderCancel":
            r = rows().filter(function(j) { return j.jobId === o.jobId })[0]
            if (!r) return no("not_found", "No render " + o.jobId + ".")
            if (r.state !== "rendering" && r.state !== "queued") return no("conflict", "This render is over: " + r.state + ".")
            Backend.renderEngine.cancelJob(o.jobId)
            return { jobId: o.jobId }
        case "luts":
            return { luts: Luts.luts.map(aboutLut) }
        case "lut": return lut(o)
        case "models":
            return { models: AiModels.models.filter(function(m) { return (!o.task || m.info.task === o.task) && (!o.present || m.state !== "absent") }).map(aboutModel),
                     devices: AiModels.devices, used: AiModels.usedText, cpuMode: AiModels.cpuMode }
        case "model": return model(o)
        case "autoColour": return autoTask ? autoTask.start(o) : no("busy", "The timeline is still loading, try again.")
        case "autoColourResult": return autoTask.apply()
        case "trackWindow": return trackTask ? trackWindow(o) : no("busy", "The timeline is still loading, try again.")
        case "trackWindowResult": return trackTask.answer()
        case "trackWindowStop": Tracker.stop(); return {}
        case "objects": return objects.list(o)
        case "objectPoint": return objects.point(o)
        case "objectPointResult": return objects.pointResult()
        case "objectTrack": return objects.track(o)
        case "objectTrackResult": return objects.trackResult()
        case "objectTrackStop": MaskTracker.stop(); MaskEdges.stop(); return {}
        case "objectChange": return objects.change(o)
        case "objectMask": return objects.workspace ? objects.mask(o) : no("busy", "The timeline is still loading, try again.")
        case "objectFollow": return objects.workspace ? objects.follow(o) : no("busy", "The timeline is still loading, try again.")
        }
        return no("invalid_argument", "Unknown command.")
    }

    function trackWindow(o) {
        var i = o.window === undefined ? 0 : o.window
        if (o.action === "clear") return trackTask.clear(o.clipId, o.nodeId, i) ? { clipId: o.clipId, nodeId: o.nodeId, window: i, cleared: true }
                                                                                 : no("conflict", "There is no track to remove, or the node / its track is locked.")
        var m = trackTask.media(o.clipId)
        if (m.why) return no("invalid_argument", m.why)
        var end = m.start + (m.to - m.from) / m.speed, now = trackTask.timelinePanel.timelineEngine.position / 1000
        var s = o.time_s !== undefined ? o.time_s : now >= m.start && now < end ? now : m.start
        if (s < m.start - 0.0005 || s >= end) return no("invalid_argument", "time_s is not in the clip: " + m.start + " - " + end + ".")
        return trackTask.start({ clipId: o.clipId, nodeId: o.nodeId, window: i, at: m.from + (s - m.start) * m.speed, direction: o.direction || "both",
                                 pan: o.pan, tilt: o.tilt, zoom: o.zoom, rotate: o.rotate })
    }

    function lut(o) {
        var r
        if (o.action === "import") {
            if (!o.path) return no("invalid_argument", "import needs the path of a .cube file.")
            r = Luts.importFile(o.path)
            return r.ok ? { lutId: r.id, name: r.name, file: r.file } : no("invalid_argument", r.message)
        }
        var l = Luts.luts.filter(function(x) { return x.id === o.lutId })[0]
        if (!l) return no("not_found", "No LUT \"" + (o.lutId || "") + "\" in the project (list_luts shows them).")
        if (o.action === "rename") {
            if (!o.name || o.name.trim() === "") return no("invalid_argument", "rename needs a name.")
            Luts.rename(l.id, o.name)
            return { lutId: l.id, name: o.name.trim(), file: l.file }
        }
        if (o.action === "export") {        // (StudioTools.cpp looked at the path)
            r = Luts.exportFile(l.id, o.path)
            return r.ok ? { lutId: l.id, name: l.name, file: l.file, path: o.path } : no("invalid_argument", r.message)
        }
        if (lutUsed(l)) return no("conflict", "A clip or a still uses this LUT: take it off there first.", { reason: "in_use" })
        Luts.remove(l.id)
        return { lutId: l.id, name: l.name, file: l.file }
    }

    function model(o) {
        var m = AiModels.item(o.modelId)
        if (!m) return no("not_found", "No AI model \"" + o.modelId + "\" (list_ai_models shows them).")
        var busy = m.state === "downloading" || m.state === "checking"
        switch (o.action) {
        case "download":
        case "delete":
            if (busy) return no("conflict", "The model is " + m.state + " now.")
            if (o.action === "download" && m.state === "ready") return no("conflict", "The model is downloaded already.")
            if (o.action === "delete" && m.state === "absent" && !m.partial) return no("conflict", "The model is not on this computer.")
            if (!settings.askAboutModel(o.modelId, o.action)) return no("busy", "Another question about a model is open in Settings.")
            return { asked: true, model: aboutModel(m) }
        case "cancel":
            if (!busy) return no("conflict", "Nothing is running for this model.")
            AiModels.cancel(o.modelId)
            break
        case "check":
            if (m.state === "absent") return no("conflict", "The model is not on this computer.")
            if (!busy) AiModels.check(o.modelId)
            break
        case "set_device":
            var d = o.device === "all" ? "" : o.device
            if (d === undefined || d !== "" && !AiModels.devices.some(function(x) { return x.id === d }))
                return no("invalid_argument", "device: all, " + AiModels.devices.map(function(x) { return x.id }).join(", ") + ".")
            AiModels.setDevice(o.modelId, d)
        }
        return { asked: false, model: aboutModel(m) }
    }
}
