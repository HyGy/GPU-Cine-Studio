import QtQuick
import VideoEditor 1.0

// The AI tools for the project as a whole (ProjectTools.cpp): the file, the
// proxies, the Clip Monitor, timelines to and from files. Called through
// StudioCommands.run(); each does what the user's own button does.
QtObject {
    id: root
    property var app: null              // main.qml's window
    property var projectDialog: null    // ProjectSettingsDialog
    property var importDialog: null     // TimelineImportDialog
    property var exportDialog: null     // TimelineExportDialog
    property var workspace: null        // EditingWorkspace
    property var logging: null          // LoggingWorkspace, null while it is not loaded
    readonly property var store: app ? app.timelineStoreRef : null
    readonly property var monitor: workspace ? workspace.sourceMonitor : null

    function no(code, message, details) { return { error: details ? { code: code, message: message, details: details } : { code: code, message: message } } }
    function has(name) { return name in handlers }
    function run(o) {
        if (!workspace || !monitor) return no("busy", "The Editing page is still loading, try again.")
        if (!/^project(Open|New|State)$/.test(o.do) && !app.isProjectOpen) return no("no_project", "No project is open.")
        return handlers[o.do](o)
    }
    readonly property var handlers: ({
        projectOpen: openProject, projectSave: saveProject, projectNew: newProject, projectState: aboutProject,
        proxies: proxies, proxyAction: proxyAction, previewScale: previewScale,
        monitorOpen: monitorOpen, monitorState: monitorState, monitorSet: monitorSet,
        exportTimelines: exportTimelines, importTimelines: importTimelines
    })

    // ---- the project file ----
    function aboutProject() {
        return { project: String(Backend.getSetting("project/name", "")), path: app.currentProjectFilePath(), unsavedChanges: app.hasUnsavedChanges() }
    }
    // What is not saved is never thrown away: only the user can do that.
    function saveFirst(o) {
        if (!app.hasUnsavedChanges()) return null
        if (o.saveCurrent === true) return app.saveProject() ? null : no("engine_error", "The open project could not be saved.")
        return no("conflict", "The open project has unsaved changes. saveCurrent: true saves it first; only the user can close it without saving.",
                  { reason: "unsaved_changes", path: app.currentProjectFilePath() })
    }
    function openProject(o) {
        if (!Backend.fileExists(o.path)) return no("not_found", "There is no such file: " + o.path)
        var stop = saveFirst(o)
        if (stop) return stop
        app.loadProject(o.path)
        return { opening: true }          // (an empty answer counts as none)
    }
    function saveProject(o) {
        if (o.asName === undefined) {
            if (!app.saveProject()) return no("engine_error", "The project could not be saved.")
        } else {
            var why = app.saveProjectAs(o.asFolder, o.asName, o.asName)
            if (why) return no("invalid_argument", why)
        }
        return aboutProject()
    }
    function newProject(o) {
        var stop = saveFirst(o)
        if (stop) return stop
        var why = projectDialog.createNew(o.folder, o.name)
        return why ? no("invalid_argument", why) : aboutProject()
    }

    // ---- proxies ----
    // sets that only a linked project has: they can be shown, not made or deleted here
    function linkedOnly() {
        var own = Backend.proxyVariants().map(function(v) { return v.key })
        return Array.from(Backend.linkedProxyVariants()).filter(function(k) { return own.indexOf(k) < 0 })
    }
    function previewScale(o) {
        var m = workspace.projectMonitor
        if (!m.timelineEngine) return no("busy", "The preview is still loading, try again.")
        if (m.previewScale !== o.scale) m.setPreviewScale(o.scale)
        return { scale: m.previewScale }
    }
    function proxies() {
        var on = Backend.proxyActiveVariant()
        return {
            enabled: app.proxyEnabledSetting(), active: on, switching: app.proxySwitchBusy === true,
            previewScale: workspace.projectMonitor.previewScale, onlyInLinkedProjects: linkedOnly(),
            sets: Backend.proxyVariants().map(function(v) {
                var s = Backend.cacheManager.proxyVariantStats(v.resolution, v.format)
                var out = { variant: v.key, resolution: v.resolution, format: v.format, active: v.key === on,
                            files: s.total, ready: s.ready, queued: s.queued, generating: s.generating, failed: s.failed, bytes: s.bytes }
                if (s.generating > 0) out.progress = s.progress
                return out
            }),
            formats: projectDialog.proxyFormats.map(function(f) {
                var r = { format: f.id, name: f.label || f.name || f.id }
                if (f.fixedResolution) r.resolution = f.fixedResolution
                return r
            })
        }
    }
    // a set whose files are being deleted to be made again
    property string remake: ""
    property var remakeItems: []        // only the videos that had one
    readonly property Connections cacheWatch: Connections {
        target: Backend.cacheManager
        function onProxyVariantDeleted(resolution, format) {
            if (root.remake !== resolution + "@" + format) return
            root.remake = ""
            Backend.cacheManager.generateMissingProxies(resolution, format, String(Backend.getSetting("project/proxyComputeDevice", "")), root.remakeItems)
            root.projectDialog.pxRefresh()
        }
    }
    function proxyAction(o) {
        var known = Backend.proxyVariants().map(function(v) { return v.key })
        switch (o.action) {
        case "create":
            var f = projectDialog.pxFormat(o.format)
            if (!f) return no("invalid_argument", "format: one of " + projectDialog.proxyFormats.map(function(x) { return x.id }).join(", ") + ".")
            var res = f.fixedResolution || o.resolution
            if (!/^[1-9]\d{1,4}x[1-9]\d{1,4}$/.test(res || "")) return no("invalid_argument", "resolution: like \"960x540\" is needed.")
            var only = o.binItemIds || [], videos = Array.from(Backend.cacheManager.videoItemIds())
            var clips = app.timelinePanelRef.clipsArray()
            for (var i = 0; i < (o.clipIds || []).length; i++) {
                var c = clips.filter(function(x) { return x.clipId === o.clipIds[i] })[0]
                if (!c) return no("not_found", "No clip " + o.clipIds[i] + ".")
                if (only.indexOf(c.sourceItemId) < 0) only = only.concat([c.sourceItemId])
            }
            for (var j = 0; j < only.length; j++)
                if (videos.indexOf(only[j]) < 0) return no("invalid_argument", "Not a video of this project's bin: " + (only[j] || "a clip without a file") + ".")
            Backend.setSetting("project/proxyEnabled", true)
            Backend.addProxyVariant(res, o.format)
            var n = Backend.cacheManager.generateMissingProxies(res, o.format, String(Backend.getSetting("project/proxyComputeDevice", "")), only)
            projectDialog.pxRefresh()
            return Object.assign({ variant: res + "@" + o.format, queuedNow: n }, proxies())
        case "switch":
            if (o.variant !== "" && known.concat(linkedOnly()).indexOf(o.variant) < 0) return no("not_found", "No proxy set " + o.variant + " in this project.", { sets: known })
            if (app.proxySwitchBusy === true) return no("busy", "A proxy switch is running, try again.")
            workspace.projectMonitor.switchActiveProxy(o.variant)
            return proxies()
        case "delete":
        case "regenerate":
            var at = (o.variant || "").indexOf("@")
            if (known.indexOf(o.variant) < 0) return no("not_found", "No proxy set " + o.variant + " in this project.", { sets: known })
            if (app.proxySwitchBusy === true || remake !== "") return no("busy", "A proxy switch or delete is running, try again.")
            var again = o.action === "regenerate"
            if (again) {
                remakeItems = Array.from(Backend.cacheManager.videoItemIds()).filter(function(id) {
                    return Backend.cacheManager.getProxyStatus(id, o.variant.substring(0, at), o.variant.substring(at + 1)) !== "none"
                })
                remake = o.variant
            }
            app.deleteProxySet(o.variant.substring(0, at), o.variant.substring(at + 1), again)
            return Object.assign({ variant: o.variant }, proxies())
        case "cancel":
            Backend.cacheManager.cancelAllProxyGeneration()
            return proxies()
        }
        return no("invalid_argument", "action: create, regenerate, switch, cancel or delete.")
    }

    // ---- the Clip Monitor ----
    function monitorOpen(o) {
        if (o.timelineId !== undefined) {
            var t = store.listItems().filter(function(x) { return x.id === o.timelineId })[0]
            if (!t) return no("not_found", "No timeline " + o.timelineId + ".")
            if (monitor.timelineId !== o.timelineId) monitor.openTimeline(o.timelineId, false)
        } else {
            var m = Backend.projectBinModel, i = m.indexFromItemId(o.binItemId)
            if (!i.valid) return no("not_found", "No bin item " + o.binItemId + ".")
            if (!m.data(i, ProjectBinModel.PathRole)) return no("invalid_argument", "This bin item has no file to show.")
            monitor.showItem(o.binItemId)
        }
        return monitorState()
    }
    function monitorState() {
        var out = editingMonitor()
        if (logging) out.logging = logging.monitorState()
        return out
    }
    function editingMonitor() {
        var p = monitor.player, fps = monitor.sourceFps, m = monitor.marks, f = monitor.positionFrame()
        var out = { ready: monitor.isStill || p.duration > 0, playing: p.playing === true, position_s: f / fps, position_frame: f, fps: fps,
                    duration_s: monitor.sourceFrames / fps, visible: monitor.visible }
        if (monitor.timelineId !== "") out.timelineId = monitor.timelineId
        else if (monitor.loadedItemId !== "") out.binItemId = monitor.loadedItemId
        else return { empty: true, visible: monitor.visible }
        if (m[0] >= 0) out.in_s = m[0] / fps
        if (m[1] >= 0) out.out_s = (m[1] + 1) / fps
        return out
    }
    function monitorSet(o) {
        var s = monitorState()
        if (s.empty) return no("not_found", "Nothing is open in the Clip Monitor: give binItemId or timelineId.")
        var marks = o.in_s !== undefined || o.out_s !== undefined, fps = monitor.sourceFps, last = monitor.sourceFrames - 1
        if ((marks || o.clearMarks === true) && !monitor.canMark) return no("invalid_argument", "In and Out cannot be set on this.")
        var first = o.clearMarks === true ? -1 : monitor.marks[0], end = o.clearMarks === true ? -1 : monitor.marks[1]
        if (o.in_s !== undefined) first = Math.round(o.in_s * fps)
        if (o.out_s !== undefined) end = Math.round(o.out_s * fps) - 1
        if (marks && (first > last || end > last || (first >= 0 && end >= 0 && first > end) || (o.out_s !== undefined && end < 0)))
            return no("invalid_argument", "in_s has to be before out_s, both inside the source (" + (monitor.sourceFrames / fps).toFixed(3) + " s).")
        if (marks || o.clearMarks === true) Backend.setBinMarks(monitor.loadedItemId, first, end)
        if (o.playing === false) monitor.player.pause()
        if (o.position_s !== undefined) monitor.goTo(Math.min(o.position_s, last / fps))
        if (o.playing === true) monitor.play()
        return monitorState()
    }

    // ---- timelines to and from files ----
    function exportTimelines(o) {
        var all = store.listItems(), ids = o.timelineIds || [store.activeId]
        for (var i = 0; i < ids.length; i++)
            if (!all.some(function(t) { return t.id === ids[i] })) return no("not_found", "No timeline " + ids[i] + ".")
        var r = exportDialog.write(o.format, o.path, ids, o.withMedia === true)
        if (!r.ok) return no("invalid_argument", r.error)
        return { path: o.path, timelineIds: ids, notes: r.notes || [] }
    }
    function importTimelines(o) {
        var found = Backend.readTimelines(o.path)
        if (!found.ok) return no("invalid_argument", found.error)
        var rows = found.rows.filter(function(r) { return !r.inner })
        var list = rows.map(function(r, i) { return { key: r.key, name: r.name || ("Timeline " + (i + 1)), clips: r.clips } })
        if (o.look === true) return { timelines: list, missingFiles: found.missing, notes: found.notes }
        var keys = o.keys || rows.map(function(r) { return r.key })
        for (var i = 0; i < keys.length; i++)
            if (!rows.some(function(r) { return r.key === keys[i] })) return no("not_found", "No timeline " + keys[i] + " in the file.", { timelines: list })
        if (!keys.length) return no("invalid_argument", "There is no timeline to import.")
        var name = o.path.replace(/^.*\//, "").replace(/\.[a-z]+$/i, "")
        var r = found.file ? store.importTimelineFile(found.file, keys, null)
                           : store.importTimelines(importDialog.withInner(JSON.parse(found.timelines), keys), name, null)
        if (!r.ok) return no(r.code === "busy" ? "busy" : "invalid_argument", r.message)
        app.startMediaCheck(app.liveTimelineClips())
        return { timelineIds: r.ids || [], activeTimelineId: store.activeId, missingFiles: found.missing, notes: (r.notes || []).concat(found.notes || []) }
    }
}
