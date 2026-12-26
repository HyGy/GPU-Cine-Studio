import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs
import QtQuick.Window
import VideoEditor 1.0
import "../editing/NestedTimelines.js" as Nested

Rectangle {
    id: renderSettings
    color: palette.button
    border.color: "#1d1d1d"
    border.width: 1

    // Színek
    readonly property color colorBackground: "#31363b"
    readonly property color colorPanel: "#232629"
    readonly property color colorText: "#eff0f1"
    readonly property color colorLabel: "#aaaaaa"
    readonly property color colorBorder: "#5d6066"
    readonly property color colorHighlight: "#3daee9"

    property alias overwriteDialog: overwriteConfirmWindow
    property alias missingDialog: missingWarnWindow

    readonly property int inputHeight: 35
    property string selectedGStreamerEncoderId: ""

    // RenderEngine emits jobEnqueued() synchronously from inside
    // startRender(), so by the time that call returns this list says whether
    // the brand-new job went straight to a pipeline or into the FIFO queue.
    property var pendingQueuedIds: []
    Connections {
        target: Backend.renderEngine
        function onJobEnqueued(jobId, startedImmediately, queuePosition) {
            if (!startedImmediately) pendingQueuedIds = pendingQueuedIds.concat([jobId])
        }
    }

    function backendKey() {
        if (selectedGStreamerEncoderId.indexOf("nvidia") !== -1) return "nvidia"
        if (selectedGStreamerEncoderId.indexOf("vaapi") !== -1) return "vaapi"
        return "cpu"
    }

    // ---- Quality / speed (per project, per encoder family) ----------------
    // The option list comes from RenderEngine::qualityOptions() for the
    // encoder element the render would really use. The choice is stored in the
    // project file (project/renderQuality/<family>, see main.qml), so it is
    // saved/loaded with the project and marks it modified.
    property var qualityOpts: []
    property string qualityFamily: ""
    property string qualitySignature: ""

    function savedQualityId(family) {
        return family ? String(Backend.getSetting("project/renderQuality/" + family, "")) : ""
    }

    // Read from the model, not currentText: inside onCurrentIndexChanged the
    // ComboBox's currentText can still be the previous entry.
    function currentCodecName() {
        var m = codecCombo.model, i = codecCombo.currentIndex
        return (m && i >= 0 && i < m.length) ? String(m[i]) : ""
    }

    function rebuildQualityOptions(force) {
        if (!Backend || !Backend.renderEngine) return
        var info = Backend.renderEngine.qualityOptions(backendKey(), currentCodecName())
        var fam = info.family || ""
        var opts = info.options || []
        var saved = savedQualityId(fam)
        var sig = fam + "|" + opts.length + "|" + saved + "|" + backendKey() + "|" + currentCodecName()
        if (!force && sig === qualitySignature) return
        qualitySignature = sig
        qualityFamily = fam
        qualityOpts = opts
        var idx = -1
        for (var i = 0; i < opts.length; i++) if (opts[i].id === saved) idx = i
        // Unknown/garbage saved value -> the family's default
        if (idx < 0) for (var j = 0; j < opts.length; j++) if (opts[j].isDefault) idx = j
        qualityCombo.currentIndex = opts.length > 0 ? Math.max(0, idx) : -1
    }

    function selectedQualityId() {
        var i = qualityCombo.currentIndex
        return (qualityOpts.length > 0 && i >= 0 && i < qualityOpts.length) ? qualityOpts[i].id : ""
    }
    function selectedQualityShort() {
        var i = qualityCombo.currentIndex
        return (qualityOpts.length > 0 && i >= 0 && i < qualityOpts.length) ? qualityOpts[i].shortLabel : ""
    }

    function doStartRender(outputPath) {
        console.log("Starting render to:", outputPath)
        var mainWindow = renderSettings.Window.window
        if (!mainWindow) return -1
        refreshLength()
        if (rangeError !== "") return -1
        var clips = mainWindow.getTimelineClipsForRender(exportTimelineId)
        var totalDuration = mainWindow.getTimelineDurationForRender(exportTimelineId)
        if (!clips || clips.length === 0) { console.log("Error: No clips"); return -1 }
        var gpuEncoderType = backendKey()
        var te = mainWindow.timelineEngineRef
        var settings = {
            "format": formatCombo.currentText, "codec": codecCombo.currentText, "resolution": resolutionCombo.currentText,
            "framerate": framerateCombo.currentText, "bitrate": parseInt(bitrateField.text) || 50, "gpuEncoder": gpuEncoderType,
            // Speed/quality option id ("" = no such setting / encoder default)
            "quality": selectedQualityId(),
            // Resolves relative LUT/overlay asset paths embedded in a
            // clip's effects JSON (ClipEffects::resolveAssetPath()).
            "projectDir": Backend.getSetting("project/location", ""),
            // Pixel-based effect parameters/transforms are project-canvas
            // pixels: the render composites at this size and scales to
            // "resolution" afterwards. The canvas the preview actually built
            // (te.canvasWidth/Height, the same CanvasSpec its restriction
            // caps use - also when the project size is "auto"), else the
            // project setting; 0 = unknown -> the backend composites at the
            // output size.
            "canvasWidth": (exportsActive && te && te.canvasWidth > 0) ? te.canvasWidth
                           : Math.max(0, parseInt(exportSetting("width")) || 0),
            "canvasHeight": (exportsActive && te && te.canvasHeight > 0) ? te.canvasHeight
                            : Math.max(0, parseInt(exportSetting("height")) || 0),
            // Render on the same timeline graph as the preview (GL or CPU
            // timeline mode), so the file matches what is on screen.
            "glTimeline": !!(te && te.glMode)
        }
        if (store) settings.timelineGrade = store.timelineGradeJson(exportTimelineId)
        if (rangeOn) { settings.rangeStart = rangeFrom; settings.rangeEnd = rangeEnd }
        var subs = subtitleMode !== "none" ? subtitleTrack : null
        if (subs && subtitleMode === "burn")
            settings.subtitles = { look: subs.look, lines: subs.lines.map(function(l) { return { s: l.s, e: l.e, text: l.text } }) }
        else if (subs) {        // its times begin with the file
            var a = rangeOn ? rangeFrom : 0, b = rangeOn ? rangeEnd : Infinity
            settings.subtitleFile = { path: srtPath(outputPath), lines: subs.lines.filter(function(l) { return l.e > a && l.s < b }).map(function(l) {
                return { s: Math.max(0, l.s - a), e: Math.min(l.e, b) - a, text: l.text } }) }
        }
        // The row is only created once the backend has accepted the
        // request and told us the job's id - creating it blindly is
        // exactly what used to make a rejected render steal the
        // running render's progress updates.
        // The timeline's name (and range) goes on the job row. The engine snapshots the clips, so a
        // timeline switch while the job runs / waits does not change it.
        var timelineName = !store ? "" : exportsActive ? store.activeName() : store.items.get(exportTimelineId).name
        if (rangeOn) timelineName += "  " + toTimecode(rangeFrom) + " - " + toTimecode(rangeTo)
        var jobId = Backend.renderEngine.startRender(outputPath, clips, totalDuration, settings)
        if (jobId < 0) return -1

        var queued = lastQueued = pendingQueuedIds.indexOf(jobId) !== -1
        jobStarted(jobId, queued, filenameField.text, locationField.text, resolutionCombo.currentText, framerateCombo.currentText,
                   codecCombo.currentText, formatCombo.currentText,
                   bitrateField.text + " Mbps" + (selectedQualityShort() !== "" ? " \u00b7 " + selectedQualityShort() : ""), "Export", encoderCombo.currentText,
                   timelineName)
        pendingQueuedIds = []
        return jobId
    }

    // Same Window-based confirm pattern as TimelineToolbar.qml's
    // deleteTrackWindow (a Window, not a Popup, for guaranteed Z-order
    // above the native video area in this app's Quick scene).
    Window {
        id: overwriteConfirmWindow
        title: "Output file already exists"
        modality: Qt.ApplicationModal
        flags: Qt.Dialog
        width: 420
        height: 160
        visible: false
        color: renderSettings.colorPanel

        property string pendingOutputPath: ""

        property bool alsoSrt: false

        property var mainWin: renderSettings.Window.window
        transientParent: mainWin
        x: mainWin ? mainWin.x + (mainWin.width - width) / 2 : 100
        y: mainWin ? mainWin.y + (mainWin.height - height) / 2 : 100

        // Esc = the "Cancel" button
        Shortcut {
            sequences: [StandardKey.Cancel]
            enabled: overwriteConfirmWindow.visible
            onActivated: overwriteConfirmWindow.visible = false
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 16
            spacing: 12

            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: renderSettings.colorText
                text: "\"" + overwriteConfirmWindow.pendingOutputPath + "\"" + (overwriteConfirmWindow.alsoSrt ? " or its .srt file" : "") + " already exists.\nOverwrite it with this render?"
            }

            Item { Layout.fillHeight: true }

            Row {
                Layout.alignment: Qt.AlignRight
                spacing: 8

                Button {
                    focusPolicy: Qt.NoFocus
                    text: "Cancel"
                    onClicked: overwriteConfirmWindow.visible = false
                }
                Button {
                    focusPolicy: Qt.NoFocus
                    text: "Overwrite"
                    onClicked: {
                        var path = overwriteConfirmWindow.pendingOutputPath
                        overwriteConfirmWindow.visible = false
                        renderSettings.doStartRender(path)
                    }
                }
            }
        }
    }

    // Signal definition - includes deviceName
    // jobId comes from RenderEngine::startRender(); `queued` is true when the
    // engine could not start it immediately (a render on the same encoder
    // backend, or to the same output file, is still running) and parked it in
    // the FIFO queue instead. A request is never rejected any more.
    // ---- The AI's tools (StudioCommands.qml): the page is set as by hand, then started.
    property bool wanted: false         // asked for while the page is not shown
    function freshLists() {
        refreshLength(); if (!rangeOn) resetRange()
        rebuildResolutionList(false); rebuildFramerateList(false); updateBitrateDefault(); rebuildQualityOptions(false)
    }
    function deviceList() { var l = Backend.gpuDevices || [], o = []; for (var i = 0; i < l.length; i++) o.push({ id: String(l[i].id), name: l[i].name, codecs: Array.from(l[i].encoders || []) }); return o }
    function settingsForAi() {
        freshLists()
        return { settings: currentForAi(), choices: {
            timelines: timelineChoices.slice(1).map(function(t) { return { id: t.id, name: store.items.get(t.id).name } }), devices: deviceList(), formats: formatCombo.model,
            resolutions: resolutionCombo.model, framerates: framerateCombo.model,
            qualities: qualityOpts.map(function(q) { return { id: q.id, label: q.label } }), subtitleTracks: subtitleTracks.map(function(t) { return { id: t.id, name: subtitleTitle(t) } }) } }
    }
    function currentForAi() {
        var d = deviceList()[encoderCombo.currentIndex]
        return { timelineId: exportTimelineId, range: rangeOn ? { from_s: rangeFrom, to_s: rangeEnd } : null, device: d ? d.id : "cpu", codec: currentCodecName(),
                 format: formatCombo.currentText, resolution: resolutionCombo.currentText, framerate: framerateCombo.currentText, bitrate_mbps: parseInt(bitrateField.text) || 50,
                 quality: selectedQualityId(), subtitles: subtitleMode, subtitleTrackId: subtitleTrack ? subtitleTrack.id : "", folder: locationField.text, fileName: filenameField.text }
    }
    // Everything is looked at before anything is set. o.look: do not start.
    function startForAi(o) {
        function no(message) { return { error: { code: "invalid_argument", message: message } } }
        var list = function(l) { return Array.from(l).join(", ") }
        var tid = o.timelineId === undefined ? exportTimelineId : o.timelineId === (store ? store.activeId : "") ? "" : o.timelineId
        if (tid !== "" && !(store && store.items.has(tid))) return { error: { code: "not_found", message: "No timeline " + tid + "." } }
        var devices = deviceList(), di = encoderCombo.currentIndex
        if (o.device !== undefined) di = devices.findIndex(function(d) { return d.id === o.device })
        if (di < 0 || !devices[di]) return no("device: " + list(devices.map(function(d) { return d.id })))
        var codecs = devices[di].codecs.length ? devices[di].codecs : ["H.264"]
        var codec = o.codec !== undefined ? codecs.filter(function(c) { return c === o.codec || c.split(" ")[0] === o.codec })[0]
                  : codecs.indexOf(currentCodecName()) >= 0 ? currentCodecName() : codecs.filter(function(c) { return /H.265|HEVC/.test(c) })[0] || codecs[0]
        if (!codec) return no("codec: " + devices[di].name + " has " + list(codecs) + ".")
        var format = o.format || formatCombo.currentText
        if (format === "WEBM" && !/VP9|AV1/.test(codec)) return no("WEBM takes VP9 and AV1 only, not " + codec + ".")
        if (o.from_s !== undefined && o.to_s !== undefined && !(o.to_s > o.from_s)) return no("to_s has to be after from_s.")

        var before = exportTimelineId
        if (tid !== exportTimelineId) chooseTimeline(tid)
        freshLists()
        function stop(message) { if (before !== tid) chooseTimeline(before); return no(message) }
        function at(model, v) { return model.findIndex(function(x) { var n = x.split(" ")[0]; return x === v || n === v || !isNaN(n) && Number(n) === Number(v) }) }
        if (exportLength <= 0) return stop("This timeline is empty.")
        if (o.from_s !== undefined && o.from_s >= exportLength) return stop("from_s is after the end of the timeline (" + exportLength.toFixed(2) + " s).")
        var ri = o.resolution === undefined ? resolutionCombo.currentIndex : at(resolutionCombo.model, o.resolution)
        if (ri < 0) return stop("resolution: " + list(resolutionCombo.model))
        var fi = o.framerate === undefined ? framerateCombo.currentIndex : at(framerateCombo.model, o.framerate)
        if (fi < 0) return stop("framerate: " + list(framerateCombo.model))
        var quality = Backend.renderEngine.qualityOptions(/nvidia|vaapi/.test(devices[di].id) ? devices[di].id.split("-")[0] : "cpu", codec)
        if (o.quality !== undefined && !(quality.options || []).some(function(q) { return q.id === o.quality })) return stop("quality: " + list((quality.options || []).map(function(q) { return q.id })))
        if (o.subtitleTrackId !== undefined && !subtitleTracks.some(function(t) { return t.id === o.subtitleTrackId })) return stop("subtitleTrackId: " + list(subtitleTracks.map(function(t) { return t.id })))
        if (o.subtitles && o.subtitles !== "none" && subtitleTracks.length === 0) return stop("This timeline has no subtitle track.")

        if (di !== encoderCombo.currentIndex) encoderCombo.currentIndex = di
        codecCombo.currentIndex = codecCombo.model.indexOf(codec)
        formatCombo.currentIndex = formatCombo.model.indexOf(format)
        resolutionCombo.currentIndex = ri
        framerateCombo.currentIndex = fi
        if (o.bitrate_mbps !== undefined) { bitrateUserEdited = true; bitrateField.text = String(o.bitrate_mbps) }
        if (o.quality !== undefined) Backend.setSetting("project/renderQuality/" + quality.family, o.quality)
        rebuildQualityOptions(true)
        rangeOn = o.from_s !== undefined || o.to_s !== undefined
        resetRange()
        if (o.from_s !== undefined) rangeFrom = Math.round(o.from_s / frameSec) * frameSec
        if (o.to_s !== undefined) rangeTo = Math.max(rangeFrom, Math.min(exportLength, Math.round(o.to_s / frameSec) * frameSec) - frameSec)
        if (o.subtitles !== undefined) subtitleChoice = o.subtitles
        if (o.subtitleTrackId !== undefined) subtitleTrackId = o.subtitleTrackId
        if (o.folder !== undefined) locationField.text = o.folder.length > 1 ? o.folder.replace(/\/+$/, "") : o.folder
        var ext = "." + format.toLowerCase(), name = (o.fileName !== undefined ? o.fileName : filenameField.text).trim()
        filenameField.text = name.toLowerCase().endsWith(ext) ? name : name.replace(/\.(mp4|mkv|mov|webm)$/i, "") + ext

        var path = locationField.text + "/" + filenameField.text
        var r = { started: false, path: path, length_s: Math.round((rangeOn ? rangeEnd - rangeFrom : exportLength) * 1000) / 1000, settings: currentForAi(), warnings: [] }
        if (subtitleMode === "srt") r.subtitleFile = srtPath(path)
        if (warnMissingMedia(path, true)) r.warnings.push("Some source files are missing: they are black / silent in the video.")
        if (o.look || o.start === false) return r
        r.jobId = doStartRender(path)
        if (r.jobId < 0) return { error: { code: "engine_error", message: "The render could not be started." } }
        r.started = true
        r.queued = lastQueued
        return r
    }
    property bool lastQueued: false

    signal jobStarted(int jobId, bool queued, string filename, string path, string resolution, string fps, string codec, string format, string bitrate, string type, string deviceName, string timelineName)

    Component.onCompleted: { initTimer.start() }
    Timer { id: initTimer; interval: 50; repeat: false; onTriggered: initData() }

    // Deliberately NOT re-run on every Render-tab visit (that would
    // stomp the user's own manual codec/resolution/bitrate choices each
    // time they tab away and back). The actual fix for "Automatic
    // profile" not taking effect is upstream, in TimelinePanel.qml's
    // maybeResolveAutoProfile(): project/width|height|fps get resolved
    // from the FIRST video clip's real metadata and written back as
    // concrete numbers the moment that clip lands on the timeline - by
    // the time this tab is ever opened, project/width is no longer the
    // literal string "auto", so this one-shot initData() already sees
    // the right numbers. The findFirstVideoClipMetadata() fallback below
    // only matters for the edge case of opening this tab while the
    // timeline is still empty and the profile is still unresolved.

    // Picks the project's OWN first video clip's real metadata when the
    // project profile is "Automatic (detect from first video)" -
    // ProjectSettingsDialog.qml stores that choice as the literal STRING
    // "auto" for project/width|height|fps, and nothing anywhere else in
    // the app ever resolves it to a real number - every "auto" read site
    // was silently falling back to a hardcoded 1920x1080/30fps/H.264/MP4
    // guess instead. This is the one read site that actually needs the
    // real answer (what the user will render), so it's the one that
    // does the resolving.
    function findFirstVideoClipMetadata() {
        var mainWindow = renderSettings.Window.window
        if (!mainWindow || !mainWindow.timelinePanelRef) return null
        var clips = mainWindow.timelinePanelRef.clipsArray()
        var first = null
        for (var i = 0; i < clips.length; i++) {
            var c = clips[i]
            if (!c.hasVideo) continue
            if (first === null || c.startTime < first.startTime) first = c
        }
        if (!first || !first.sourceItemId) return null
        var meta = Backend.projectBinModel.getItemMetadata(first.sourceItemId)
        if (!meta || !meta.resolution) return null
        meta.itemPath = first.itemPath || ""
        return meta
    }

    // "3840x2160" -> {w:3840,h:2160}, or null if unparseable (e.g. the
    // item's metadata extraction hasn't completed yet).
    function parseResolutionString(s) {
        if (!s) return null
        var m = /^(\d+)x(\d+)/.exec(s)
        if (!m) return null
        return { w: parseInt(m[1]), h: parseInt(m[2]) }
    }

    // "23.98 fps" -> 23.98
    function parseFpsString(s) {
        if (!s) return NaN
        var m = /([\d.]+)/.exec(s)
        return m ? parseFloat(m[1]) : NaN
    }

    // ---- Resolution list, built from the project canvas ------------------
    // Nearest even integer (4:2:0 needs even dimensions).
    function nearestEven(v) { return 2 * Math.round(v / 2) }

    // First entry is the project canvas itself ("WxH (Project)"); then
    // proportionally scaled versions that are strictly narrower. Every
    // string keeps the leading "WxH " form RenderEngine parses.
    function buildResolutionList(W, H) {
        var list = [W + "x" + H + " (Project)"]
        var targets = (W > 3840) ? [3840, 1920, 1280] : [1920, 1280]
        for (var i = 0; i < targets.length; i++) {
            var tw = targets[i]
            if (tw >= W) continue
            list.push(tw + "x" + nearestEven(H * tw / W) + " (" + tw + " wide)")
        }
        return list
    }

    // ---- What is exported: which timeline, and which part of it -----------
    // "" = the active timeline, whichever that is when Start is pressed.
    property string exportTimelineId: ""
    readonly property var store: { var w = renderSettings.Window.window; return w ? w.timelineStoreRef : null }
    readonly property bool exportsActive: exportTimelineId === "" || !store || exportTimelineId === store.activeId
    readonly property var timelineChoices: store
        ? [{ id: "", label: "Active timeline (" + store.activeName() + ")" }].concat(store.comboModel()) : []
    onTimelineChoicesChanged: {                 // the chosen one was deleted
        for (var i = 0; i < timelineChoices.length; i++) if (timelineChoices[i].id === exportTimelineId) return
        if (timelineChoices.length) chooseTimeline("")
    }
    function exportSetting(key) {
        if (exportsActive) return Backend.getSetting("project/" + key, "auto")
        var it = store.items.get(exportTimelineId)
        return store.normalizeSettings(it ? it.settings : null)[key]
    }
    function chooseTimeline(id) {
        exportTimelineId = id
        resetToProjectProfile()
    }

    // Subtitles: "none" | "burn" (in the picture) | "srt" (a file beside the video)
    property string subtitleChoice: "none"
    property string subtitleTrackId: ""         // "" = the one that is shown
    readonly property var subtitleTracks: {
        if (!store || !(visible || wanted)) return []
        if (exportsActive) { var w = renderSettings.Window.window; return w && w.timelinePanelRef ? w.timelinePanelRef.subtitles.tracks : [] }
        var it = store.items.get(exportTimelineId)
        return (it && it.state && it.state.subtitles) || []
    }
    readonly property var subtitleTrack: subtitleTracks.filter(function(t) { return t.id === subtitleTrackId })[0]
                                         || subtitleTracks.filter(function(t) { return !t.hidden })[0] || subtitleTracks[0] || null
    readonly property string subtitleMode: subtitleTrack ? subtitleChoice : "none"
    function subtitleTitle(t) { return t.name ? t.name : "Subtitles " + t.id.slice(1) }
    function srtPath(video) { return video.replace(/\.[^.\/]*$/, "") + ".srt" }

    property bool rangeOn: false
    property real rangeFrom: 0          // seconds, first frame
    property real rangeTo: 0            // seconds, last frame (it is exported too)
    property real exportLength: 0       // of the chosen timeline, see refreshLength()
    readonly property real frameSec: { framerateSignature; return 1 / Math.max(1, parseFloat(currentFpsString())) }
    readonly property real rangeEnd: Math.min(exportLength, rangeTo + frameSec)
    readonly property string rangeError: !rangeOn ? ""
        : exportLength <= 0 ? "This timeline is empty."
        : rangeFrom >= exportLength ? "The start is after the end of the timeline."
        : rangeTo < rangeFrom ? "The end is before the start." : ""
    function refreshLength() {
        var w = renderSettings.Window.window
        var len = w && w.getTimelineDurationForRender ? w.getTimelineDurationForRender(exportTimelineId) : 0
        if (Math.abs(len - exportLength) > 1e-6) exportLength = len
    }
    function resetRange() {
        refreshLength()
        rangeFrom = 0
        rangeTo = Math.max(0, exportLength - frameSec)
    }
    function exportPlayhead() {
        var w = renderSettings.Window.window
        var t = exportsActive ? (w.timelineEngineRef ? w.timelineEngineRef.position / 1000 : 0)
                              : ((store.items.get(exportTimelineId).view || {}).playhead_s || 0)
        return Math.round(t / frameSec) * frameSec
    }
    // HH:MM:SS:FF like the Project Monitor: whole seconds, then frames.
    function toTimecode(sec) {
        var fps = 1 / frameSec, total = Math.max(0, Math.round(sec * fps))
        var secs = Math.floor(total / fps + 1e-9), fr = Math.max(0, total - Math.ceil(secs * fps - 1e-6))
        function p(v) { return String(v).padStart(2, "0") }
        return p(Math.floor(secs / 3600)) + ":" + p(Math.floor(secs / 60) % 60) + ":" + p(secs % 60) + ":" + p(fr)
    }
    // Also "1:20" (m:s) and "80" (s); -1 = not a time.
    function fromTimecode(text) {
        var t = String(text).trim()
        if (!/^\d+([:;.]\d+){0,3}$/.test(t)) return -1
        var n = t.split(/[:;.]/).map(Number), fr = n.length === 4 ? n.pop() : 0, secs = 0, fps = 1 / frameSec
        for (var i = 0; i < n.length; i++) secs = secs * 60 + n[i]
        return (Math.ceil(secs * fps - 1e-6) + fr) / fps
    }

    // The canvas the render list is based on: the project's numbers, or for
    // an "auto" project the first video clip's metadata (today's behaviour),
    // or 1920x1080 when nothing is known yet.
    function currentCanvas() {
        var w = exportSetting("width")
        var h = exportSetting("height")
        var W = parseInt(w), H = parseInt(h)
        if (!(W > 0 && H > 0)) {
            var meta = findFirstVideoClipMetadata()
            var res = meta ? parseResolutionString(meta.resolution) : null
            if (res) { W = res.w; H = res.h } else { W = 1920; H = 1080 }
        }
        return { w: (W + 1) & ~1, h: (H + 1) & ~1 }
    }

    property string resolutionSignature: ""
    // Rebuild the list when the canvas changed (or force). Keeps the user's
    // selection if the same entry still exists, otherwise falls back to the
    // Project entry (index 0).
    function rebuildResolutionList(force) {
        var c = currentCanvas()
        var sig = c.w + "x" + c.h
        if (!force && sig === resolutionSignature) return
        resolutionSignature = sig
        var prev = resolutionCombo.currentText
        var list = buildResolutionList(c.w, c.h)
        resolutionCombo.model = list
        var idx = list.indexOf(prev)
        resolutionCombo.currentIndex = idx >= 0 ? idx : 0
    }

    onVisibleChanged: if (visible) { refreshLength(); if (!rangeOn) resetRange(); rebuildResolutionList(false); rebuildFramerateList(false); updateBitrateDefault(); rebuildQualityOptions(false) }
    // Profile changes made in the Project Settings dialog (or an "auto"
    // profile resolving) have no change signal, so poll cheaply while visible.
    Timer {
        interval: 1000; repeat: true; running: renderSettings.visible
        onTriggered: { renderSettings.refreshLength(); renderSettings.rebuildResolutionList(false); renderSettings.rebuildFramerateList(false); renderSettings.updateBitrateDefault(); renderSettings.rebuildQualityOptions(false) }
    }

    // ---- Frame-rate list, built like the resolution list ------------------
    // First entry "<project fps> fps (Project)" (the default), then the
    // standard rates without repeating the project's own. RenderEngine parses
    // the leading number through the shared FrameRate::parse().
    readonly property var standardFps: ["23.98", "24", "25", "29.97", "30", "50", "59.94", "60"]

    // The project's frame rate as the setting string; for an "auto" project
    // the first video clip's metadata, or "30" (what the timeline uses) when
    // nothing is known yet.
    function currentFpsString() {
        var f = String(exportSetting("fps"))
        if (!isNaN(parseFloat(f)) && parseFloat(f) > 0) return f
        var meta = findFirstVideoClipMetadata()
        var v = meta ? parseFpsString(meta.frameRate) : NaN
        return (!isNaN(v) && v > 0) ? String(v) : "30"
    }

    function buildFramerateList(projFps) {
        var list = [projFps + " fps (Project)"]
        var pv = parseFloat(projFps)
        for (var i = 0; i < standardFps.length; i++) {
            if (Math.abs(parseFloat(standardFps[i]) - pv) < 0.005) continue
            list.push(standardFps[i] + " fps")
        }
        return list
    }

    property string framerateSignature: ""

    // A timeline switch (main.qml): the resolution and frame-rate lists are
    // rebuilt from the new active timeline's profile and their "(Project)"
    // entries selected. Codec / format / bitrate / quality stay as they are.
    function resetToProjectProfile() {
        resetRange()
        rebuildResolutionList(true)
        resolutionCombo.currentIndex = 0
        rebuildFramerateList(true)
        framerateCombo.currentIndex = 0
    }
    // test seams
    function selectCpuEncoderForTests() {
        var devices = Backend.gpuDevices || []
        for (var i = 0; i < devices.length; i++) {
            var id = String(devices[i].id)
            if (id.indexOf("nvidia") < 0 && id.indexOf("vaapi") < 0) { encoderCombo.currentIndex = i; return backendKey() }
        }
        return backendKey()
    }
    function setBitrateForTests(mbps) { bitrateUserEdited = true; bitrateField.text = String(mbps) }
    function setOutputForTests(dir, name) { locationField.text = dir; filenameField.text = name }
    function resolutionTextForTests() { return resolutionCombo.currentText }
    function framerateTextForTests() { return framerateCombo.currentText }
    function rebuildFramerateList(force) {
        var f = currentFpsString()
        if (!force && f === framerateSignature) return
        framerateSignature = f
        var prev = framerateCombo.currentText
        var list = buildFramerateList(f)
        framerateCombo.model = list
        var idx = list.indexOf(prev)
        framerateCombo.currentIndex = idx >= 0 ? idx : 0
    }

    // Selects the codecCombo entry whose text matches the source clip's
    // codec family (e.g. source "H.265 (Main 10 Profile)" -> any
    // available "H.265"/"HEVC" encoder option), if the chosen encoder
    // device offers one - falls back to leaving whatever updateCodecs()
    // already selected (index 0) otherwise.
    function selectCodecComboForSource(sourceVideoCodec) {
        if (!sourceVideoCodec) return
        var family = sourceVideoCodec.indexOf("H.265") !== -1 || sourceVideoCodec.indexOf("HEVC") !== -1 ? ["H.265", "HEVC"]
                    : sourceVideoCodec.indexOf("H.264") !== -1 || sourceVideoCodec.indexOf("AVC") !== -1 ? ["H.264", "AVC"]
                    : sourceVideoCodec.indexOf("AV1") !== -1 ? ["AV1"]
                    : sourceVideoCodec.indexOf("VP9") !== -1 ? ["VP9"]
                    : null
        if (!family) return
        var model = codecCombo.model
        for (var i = 0; i < model.length; i++) {
            for (var j = 0; j < family.length; j++) {
                if (model[i].indexOf(family[j]) !== -1) { codecCombo.currentIndex = i; return }
            }
        }
    }

    // Highest video bitrate among the timeline's own clips, in whole
    // Mbps, or null if no clip has bitrate metadata yet. Deliberately
    // the MAX across all clips (not just the first) - rendering at
    // less than the richest source clip's bitrate would visibly
    // re-compress it down.
    function findMaxVideoBitrateMbps() {
        var mainWindow = renderSettings.Window.window
        if (!mainWindow || !mainWindow.timelinePanelRef) return null
        var clips = mainWindow.timelinePanelRef.clipsArray()
        var maxKbps = 0
        for (var i = 0; i < clips.length; i++) {
            var c = clips[i]
            if (!c.hasVideo || !c.sourceItemId) continue
            var meta = Backend.projectBinModel.getItemMetadata(c.sourceItemId)
            if (!meta || !meta.bitrate) continue
            var m = /([\d.]+)/.exec(meta.bitrate) // "12345 kbps" -> 12345
            if (!m) continue
            var kbps = parseFloat(m[1])
            if (kbps > maxKbps) maxKbps = kbps
        }
        if (maxKbps <= 0) return null
        return Math.max(1, Math.round(maxKbps / 1000))
    }

    // The bitrate field defaults to the richest source clip's bitrate (bin
    // metadata of the ORIGINAL media - never the proxy). initData() runs once
    // shortly after startup, before any project/metadata exists, so this is
    // re-run when the tab becomes visible, on the poll timer and whenever a
    // bin item's metadata arrives - until the user types into the field.
    property bool bitrateUserEdited: false
    function updateBitrateDefault() {
        if (bitrateUserEdited) return
        var mbps = findMaxVideoBitrateMbps()
        if (mbps !== null && bitrateField.text !== String(mbps)) bitrateField.text = String(mbps)
    }

    Connections {
        target: Backend.projectBinModel
        function onItemMetadataUpdated(itemId) { renderSettings.updateBitrateDefault() }
    }

    // H.265 is the preferred default codec (better compression at the
    // same bitrate than H.264) whenever the selected encoder device
    // actually offers it. Returns false (leaving updateCodecs()'s own
    // index-0 choice in place) if it doesn't.
    function selectHevcIfAvailable() {
        var model = codecCombo.model
        for (var i = 0; i < model.length; i++) {
            if (model[i].indexOf("H.265") !== -1 || model[i].indexOf("HEVC") !== -1) {
                codecCombo.currentIndex = i
                return true
            }
        }
        return false
    }

    function selectFormatComboForSource(sourcePath) {
        if (!sourcePath) return
        var ext = sourcePath.split(".").pop().toUpperCase()
        var map = { "MP4": "MP4", "M4V": "MP4", "MKV": "MKV", "MOV": "MOV", "WEBM": "WEBM" }
        var target = map[ext]
        if (!target) return
        var model = formatCombo.model
        var idx = model.indexOf(target)
        if (idx >= 0) formatCombo.currentIndex = idx
    }

    function initData() {
        try {
            if (Backend) {
                var savedFileName = Backend.getSetting("project/fileName", "");
                var savedLocation = Backend.getSetting("project/location", "");

                if (savedFileName !== "") {
                    var baseName = savedFileName.replace(/\.[^/.]+$/, "");
                    filenameField.text = baseName + ".mp4";
                } else {
                    filenameField.text = "output.mp4";
                }

                if (savedLocation !== "") locationField.text = savedLocation;
                else locationField.text = Backend.getDefaultVideosPath();

                var deviceNames = [];
                var devices = Backend.gpuDevices;
                if (devices) { for (var i = 0; i < devices.length; i++) deviceNames.push(devices[i].name + " (" + devices[i].type + ")"); }

                if (deviceNames.length > 0) { encoderCombo.model = deviceNames; encoderCombo.currentIndex = 0; updateCodecs(0); }
                else { encoderCombo.model = ["Software (CPU)"]; }

                var w = Backend.getSetting("project/width", "auto");
                var h = Backend.getSetting("project/height", "auto");
                var fpsSetting = Backend.getSetting("project/fps", "auto");
                var isAuto = (w === "auto" || h === "auto" || fpsSetting === "auto")
                var firstClipMeta = isAuto ? findFirstVideoClipMetadata() : null
                rebuildResolutionList(true)

                rebuildFramerateList(true)
                if (firstClipMeta) {
                    selectFormatComboForSource(firstClipMeta.itemPath)
                }

                // Prefer H.265 regardless of source codec (better
                // compression at the same bitrate); only fall back to
                // matching the source's own codec family if this
                // encoder device doesn't offer H.265 at all.
                if (!selectHevcIfAvailable() && firstClipMeta) {
                    selectCodecComboForSource(firstClipMeta.videoCodec)
                }

                updateBitrateDefault()
            }
        } catch(e) { console.error(e); }
    }

    function updateCodecs(index) {
        if (!Backend || !Backend.gpuDevices) return;
        var devices = Backend.gpuDevices;
        if (index >= 0 && index < devices.length) {
            var device = devices[index];
            selectedGStreamerEncoderId = device.id;
            var encoders = device.encoders;
            codecCombo.model = (encoders && encoders.length > 0) ? encoders : ["H.264"];
            codecCombo.currentIndex = 0;
            rebuildQualityOptions(false)
        }
    }

    FolderDialog { id: folderDialog; title: "Select Render Output Folder"; onAccepted: locationField.text = selectedFolder.toString().replace("file://", "") }

    ColumnLayout {
        anchors.fill: parent; spacing: 0
        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 50; color: colorPanel
            Text { anchors.centerIn: parent; text: "Render Settings"; font.bold: true; font.pixelSize: 16; color: colorText }
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: colorBorder }

        Rectangle {
            Layout.fillWidth: true; Layout.fillHeight: true; color: colorBackground
            StackLayout {
                anchors.fill: parent; currentIndex: 0
                ScrollView {
                    id: scrollView; Layout.fillWidth: true; Layout.fillHeight: true; clip: true; ScrollBar.horizontal.policy: ScrollBar.AlwaysOff; contentWidth: availableWidth 
                    ColumnLayout {
                        anchors.left: parent.left; anchors.right: parent.right; anchors.margins: 20; spacing: 15; Item { Layout.preferredHeight: 10 }
                        Label { text: "Filename:"; color: colorLabel; font.pixelSize: 12 }
                        TextField { id: filenameField; Layout.fillWidth: true; Layout.preferredHeight: inputHeight; text: "output.mp4"; color: colorText; selectByMouse: true; background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 } }
                        Label { text: "Location:"; color: colorLabel; font.pixelSize: 12 }
                        RowLayout { Layout.fillWidth: true; spacing: 5
                            TextField { id: locationField; Layout.fillWidth: true; Layout.preferredHeight: inputHeight; text: "Loading..."; color: colorText; readOnly: true; background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 } }
                            Button { text: "Browse"; Layout.preferredHeight: inputHeight; onClicked: folderDialog.open(); background: Rectangle { color: parent.down ? "#4a7ea8" : "#5e92c2"; radius: 3 } contentItem: Text { text: parent.text; color: "white"; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter; font.pixelSize: 11 } }
                            Button {
                                text: "Open Folder"
                                Layout.preferredHeight: inputHeight
                                // QDesktopServices::openUrl() on a directory path opens it in
                                // the OS file manager - same call BackendManager already uses
                                // for "open this file", just pointed at a folder instead.
                                onClicked: Backend.openFile(locationField.text)
                                background: Rectangle { color: parent.down ? "#4a7ea8" : "#5e92c2"; radius: 3 }
                                contentItem: Text { text: parent.text; color: "white"; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter; font.pixelSize: 11 }
                            }
                        }
                        Rectangle { Layout.fillWidth: true; height: 1; color: colorBorder; Layout.topMargin: 10 }
                        Label { text: "Timeline:"; color: colorLabel; font.pixelSize: 12 }
                        ComboBox {
                            id: timelineCombo; objectName: "renderTimelineCombo"
                            Layout.fillWidth: true; Layout.preferredHeight: inputHeight
                            model: renderSettings.timelineChoices; textRole: "label"
                            currentIndex: {
                                var c = renderSettings.timelineChoices
                                for (var i = 0; i < c.length; i++) if (c[i].id === renderSettings.exportTimelineId) return i
                                return 0
                            }
                            onActivated: function(index) { renderSettings.chooseTimeline(renderSettings.timelineChoices[index].id) }
                            contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; elide: Text.ElideRight }
                            background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 }
                        }
                        Label { text: "Range:"; color: colorLabel; font.pixelSize: 12 }
                        ComboBox {
                            id: rangeCombo; objectName: "renderRangeCombo"
                            Layout.fillWidth: true; Layout.preferredHeight: inputHeight
                            model: ["Whole timeline", "From - to"]
                            currentIndex: renderSettings.rangeOn ? 1 : 0
                            onActivated: function(index) { renderSettings.rangeOn = index === 1; renderSettings.refreshLength() }
                            contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8 }
                            background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 }
                        }
                        GridLayout {
                            visible: renderSettings.rangeOn
                            Layout.fillWidth: true
                            columns: 3; columnSpacing: 8; rowSpacing: 6
                            component TimeField: TextField {
                                property real seconds: 0
                                signal edited(real sec)
                                Layout.fillWidth: true; Layout.preferredHeight: inputHeight
                                color: colorText; selectByMouse: true
                                background: Rectangle { color: colorPanel; border.color: parent.activeFocus ? colorHighlight : colorBorder; radius: 3 }
                                function show() { text = renderSettings.toTimecode(seconds) }
                                onSecondsChanged: show()
                                Component.onCompleted: show()
                                onEditingFinished: { var v = renderSettings.fromTimecode(text); if (v >= 0) edited(v); show() }
                                Connections { target: renderSettings; function onFrameSecChanged() { show() } }
                            }
                            component HeadButton: Button {
                                text: "Playhead"; Layout.preferredHeight: inputHeight
                                ToolTip.visible: hovered; ToolTip.text: "Take the playhead position of this timeline"
                                background: Rectangle { color: parent.down ? "#4a7ea8" : "#5e92c2"; radius: 3 }
                                contentItem: Text { text: parent.text; color: "white"; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter; font.pixelSize: 11 }
                            }
                            Label { text: "From"; color: colorLabel; font.pixelSize: 12 }
                            TimeField { objectName: "renderFrom"; seconds: renderSettings.rangeFrom; onEdited: function(sec) { renderSettings.rangeFrom = sec } }
                            HeadButton { onClicked: renderSettings.rangeFrom = renderSettings.exportPlayhead() }
                            Label { text: "To"; color: colorLabel; font.pixelSize: 12 }
                            TimeField { objectName: "renderTo"; seconds: renderSettings.rangeTo; onEdited: function(sec) { renderSettings.rangeTo = sec } }
                            HeadButton { onClicked: renderSettings.rangeTo = renderSettings.exportPlayhead() }
                        }
                        Label {
                            objectName: "renderRangeInfo"
                            Layout.fillWidth: true; wrapMode: Text.WordWrap; font.pixelSize: 11
                            color: renderSettings.rangeError !== "" ? "#f0b030" : colorLabel
                            text: renderSettings.rangeError !== "" ? renderSettings.rangeError
                                : "Length: " + renderSettings.toTimecode(renderSettings.rangeOn ? renderSettings.rangeEnd - renderSettings.rangeFrom : renderSettings.exportLength)
                                  + (renderSettings.rangeOn ? "  (the To frame is included)" : "")
                        }
                        Label { text: "Subtitles:"; color: colorLabel; font.pixelSize: 12; visible: renderSettings.subtitleTracks.length > 0 }
                        ComboBox {
                            objectName: "renderSubtitleCombo"
                            readonly property var keys: ["none", "burn", "srt"]
                            visible: renderSettings.subtitleTracks.length > 0
                            Layout.fillWidth: true; Layout.preferredHeight: inputHeight
                            model: ["None", "Burnt into the picture", "Separate .srt file beside the video"]
                            currentIndex: keys.indexOf(renderSettings.subtitleChoice)
                            onActivated: function(index) { renderSettings.subtitleChoice = keys[index] }
                            contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; elide: Text.ElideRight }
                            background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 }
                        }
                        ComboBox {
                            objectName: "renderSubtitleTrackCombo"
                            visible: renderSettings.subtitleTracks.length > 1 && renderSettings.subtitleChoice !== "none"
                            Layout.fillWidth: true; Layout.preferredHeight: inputHeight
                            model: renderSettings.subtitleTracks.map(renderSettings.subtitleTitle)
                            currentIndex: renderSettings.subtitleTracks.indexOf(renderSettings.subtitleTrack)
                            onActivated: function(index) { renderSettings.subtitleTrackId = renderSettings.subtitleTracks[index].id }
                            contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; elide: Text.ElideRight }
                            background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 }
                        }
                        Rectangle { Layout.fillWidth: true; height: 1; color: colorBorder; Layout.topMargin: 10 }
                        CheckBox { id: videoCheckbox; text: "Video Enabled"; checked: true; contentItem: Text { text: parent.text; color: colorText; leftPadding: parent.indicator.width + 10; font.bold: true } }
                        
                        Label { text: "Encoder Device:"; color: colorLabel; font.pixelSize: 12 }
                        ComboBox { id: encoderCombo; objectName: "encoderCombo"; Layout.fillWidth: true; Layout.preferredHeight: inputHeight; enabled: videoCheckbox.checked; onCurrentIndexChanged: updateCodecs(currentIndex); contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; elide: Text.ElideRight } background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 } }
                        
                        Label { text: "Codec:"; color: colorLabel; font.pixelSize: 12 }
                        ComboBox { id: codecCombo; objectName: "codecCombo"; onCurrentIndexChanged: renderSettings.rebuildQualityOptions(false); Layout.fillWidth: true; Layout.preferredHeight: inputHeight; enabled: videoCheckbox.checked; contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8 } background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 } }
                        // Why a codec you expected may be missing: the list is
                        // probed from the selected device's REAL encoder
                        // elements (BackendManager::detectCodecsForElement()).
                        // NVENC has no VP9 encoder on any NVIDIA GPU (VP9 is
                        // decode-only there); vavp9enc exists in GStreamer's
                        // VA plugin but only shows up when the driver offers it.
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: colorLabel
                            font.pixelSize: 11
                            font.italic: true
                            text: codecCombo.model && codecCombo.model.indexOf("VP9") === -1
                                  ? "Only codecs this device can really encode are listed. VP9 hardware encoding is not available on NVIDIA (NVENC decodes VP9 but cannot encode it); VA-API lists it only if the driver supports it - otherwise pick Software (CPU) for VP9."
                                  : "Only codecs this device can really encode are listed."
                        }
                        Label { text: "Format:"; color: colorLabel; font.pixelSize: 12 }
                        ComboBox { id: formatCombo; Layout.fillWidth: true; Layout.preferredHeight: inputHeight; model: ["MP4", "MKV", "MOV", "WEBM"]; currentIndex: 0; enabled: videoCheckbox.checked; contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8 } background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 } }
                        Label { text: "Resolution:"; color: colorLabel; font.pixelSize: 12 }
                        ComboBox { id: resolutionCombo; Layout.fillWidth: true; Layout.preferredHeight: inputHeight; model: []; enabled: videoCheckbox.checked; contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8 } background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 } }
                        Label { text: "Framerate:"; color: colorLabel; font.pixelSize: 12 }
                        ComboBox { id: framerateCombo; Layout.fillWidth: true; Layout.preferredHeight: inputHeight; model: []; enabled: videoCheckbox.checked; contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8 } background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 } }
                        Label { text: "Bitrate (Mbps):"; color: colorLabel; font.pixelSize: 12 }
                        TextField { id: bitrateField; onTextEdited: renderSettings.bitrateUserEdited = true; Layout.fillWidth: true; Layout.preferredHeight: inputHeight; text: "50"; color: colorText; selectByMouse: true; enabled: videoCheckbox.checked; validator: IntValidator { bottom: 1; top: 500 } background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 } }
                        Label { text: "Quality / speed:"; color: colorLabel; font.pixelSize: 12; visible: renderSettings.qualityOpts.length > 0 }
                        ComboBox {
                            id: qualityCombo
                            objectName: "qualityCombo"
                            visible: renderSettings.qualityOpts.length > 0
                            model: renderSettings.qualityOpts
                            textRole: "label"
                            Layout.fillWidth: true; Layout.preferredHeight: inputHeight; enabled: videoCheckbox.checked
                            // User action only (not programmatic list rebuilds): store in the project.
                            onActivated: function(index) {
                                if (renderSettings.qualityFamily !== "" && index >= 0 && index < renderSettings.qualityOpts.length) {
                                    Backend.setSetting("project/renderQuality/" + renderSettings.qualityFamily, renderSettings.qualityOpts[index].id)
                                    renderSettings.rebuildQualityOptions(false)
                                }
                            }
                            delegate: ItemDelegate {
                                required property var modelData
                                required property int index
                                width: qualityCombo.width
                                text: modelData.label
                                highlighted: qualityCombo.highlightedIndex === index
                                hoverEnabled: true
                                ToolTip.visible: hovered
                                ToolTip.delay: 400
                                ToolTip.text: modelData.description
                            }
                            contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; elide: Text.ElideRight }
                            background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 3 }
                            ToolTip.visible: hovered && qualityCombo.currentIndex >= 0
                            ToolTip.delay: 600
                            ToolTip.text: qualityCombo.currentIndex >= 0 && qualityCombo.currentIndex < renderSettings.qualityOpts.length
                                          ? renderSettings.qualityOpts[qualityCombo.currentIndex].description : ""
                        }
                        Label {
                            objectName: "qualityHelper"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: colorLabel; font.pixelSize: 11; font.italic: true
                            text: (qualityCombo.currentIndex >= 0 && qualityCombo.currentIndex < renderSettings.qualityOpts.length)
                                  ? renderSettings.qualityOpts[qualityCombo.currentIndex].description
                                  : "This encoder has no speed/quality setting."
                        }
                        Item { Layout.preferredHeight: 20 }
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true; Layout.preferredHeight: 65; color: colorPanel
            Button {
                anchors.centerIn: parent; width: 200; height: 40; text: "Start Render"
                enabled: renderSettings.rangeError === ""
                background: Rectangle { color: parent.enabled ? (parent.down ? "#2a9ad0" : colorHighlight) : "#555555"; radius: 4 }
                contentItem: Text { text: parent.text; color: "white"; font.bold: true; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                onClicked: {
                    var outputPath = locationField.text + "/" + filenameField.text
                    if (renderSettings.warnMissingMedia(outputPath)) return
                    renderSettings.startRenderCheckingOverwrite(outputPath)
                }
            }
        }
    }

    function startRenderCheckingOverwrite(outputPath) {
        // startRender()'s own conflict check only guards two
        // SIMULTANEOUSLY RUNNING jobs from writing the same
        // file - a path that already has a FINISHED render (or
        // any other file) sitting on disk gets silently
        // overwritten otherwise.
        var srt = subtitleMode === "srt" && Backend.renderEngine.outputPathExists(srtPath(outputPath))
        if (srt || Backend.renderEngine.outputPathExists(outputPath)) {
            overwriteConfirmWindow.pendingOutputPath = outputPath
            overwriteConfirmWindow.alsoSrt = srt
            overwriteConfirmWindow.visible = true
            return
        }
        renderSettings.doStartRender(outputPath)
    }

    // Source files that were not found at the last media check (project
    // load / Retry / Locate folder) render as black / silence. Returns true
    // when the warning window was shown instead of starting the render.
    function warnMissingMedia(outputPath, quiet) {
        var mav = Backend.mediaAvailability
        var mainWindow = renderSettings.Window.window
        if (!mainWindow) return false
        // timelines of other projects that cannot be read
        var gone = mainWindow.timelineStoreRef ? mainWindow.timelineStoreRef.missingLinks(exportTimelineId || mainWindow.timelineStoreRef.activeId) : []
        if (!mav || (mav.missingCount === 0 && gone.length === 0)) return false
        var missingSet = new Map()
        var cur = mav.missing
        for (var i = 0; i < cur.length; i++) missingSet.set(cur[i].path, true)
        var clips = (mainWindow.getTimelineClipsForRender(exportTimelineId) || []).filter(function(c) {
            return !rangeOn || (c.startTime < rangeEnd && c.startTime + c.durationSeconds > rangeFrom)
        })
        var files = new Map()
        var clipCount = 0
        for (var j = 0; j < clips.length; j++) {
            var lost = Nested.mediaPaths([clips[j]], rangeOn ? rangeFrom : 0, rangeOn ? rangeEnd : Infinity)
                             .map(function(p) { return mav.localPath(p) }).filter(function(p) { return missingSet.has(p) })
            if (lost.length === 0) continue
            clipCount++
            lost.forEach(function(p) { files.set(p, true) })
        }
        if (files.size === 0 && gone.length === 0) return false
        if (quiet) return true
        missingWarnWindow.linked = gone
        missingWarnWindow.pendingOutputPath = outputPath
        missingWarnWindow.fileCount = files.size
        missingWarnWindow.clipCount = clipCount
        missingWarnWindow.visible = true
        return true
    }

    Window {
        id: missingWarnWindow
        title: "Missing source files"
        modality: Qt.ApplicationModal
        flags: Qt.Dialog
        width: 460
        height: 180
        visible: false
        color: renderSettings.colorPanel

        property string pendingOutputPath: ""
        property int fileCount: 0
        property int clipCount: 0
        property var linked: []         // [{id, name}] timelines of other projects

        property var mainWin: renderSettings.Window.window
        transientParent: mainWin
        x: mainWin ? mainWin.x + (mainWin.width - width) / 2 : 100
        y: mainWin ? mainWin.y + (mainWin.height - height) / 2 : 100

        // Esc = the "Cancel" button
        Shortcut {
            sequences: [StandardKey.Cancel]
            enabled: missingWarnWindow.visible
            onActivated: missingWarnWindow.visible = false
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 16
            spacing: 12

            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: renderSettings.colorText
                text: (missingWarnWindow.linked.length === 0 ? "" : "Linked timelines of other projects are missing: "
                          + missingWarnWindow.linked.map(function(l) { return l.name }).join(", ") + (missingWarnWindow.fileCount > 0 ? ".\n" : ".\nThose parts will render as black / silence. Render anyway?"))
                      + (missingWarnWindow.fileCount === 0 ? "" : (missingWarnWindow.fileCount === 1 ? "1 source file is" : missingWarnWindow.fileCount + " source files are")
                      + " missing (used by " + missingWarnWindow.clipCount
                      + (missingWarnWindow.clipCount === 1 ? " clip" : " clips")
                      + " in this render).\nThose parts will render as black / silence. Render anyway?")
            }

            Item { Layout.fillHeight: true }

            Row {
                Layout.alignment: Qt.AlignRight
                spacing: 8

                Button {
                    focusPolicy: Qt.NoFocus
                    visible: missingWarnWindow.linked.length > 0
                    text: "Locate Project..."
                    onClicked: {
                        missingWarnWindow.visible = false
                        missingWarnWindow.mainWin.linkDialog.pick(missingWarnWindow.linked[0].id)
                    }
                }
                Button {
                    focusPolicy: Qt.NoFocus
                    visible: missingWarnWindow.fileCount > 0
                    text: "Show missing media..."
                    onClicked: {
                        missingWarnWindow.visible = false
                        Backend.mediaAvailability.requestDialog()
                    }
                }
                Button {
                    focusPolicy: Qt.NoFocus
                    text: "Cancel"
                    onClicked: missingWarnWindow.visible = false
                }
                Button {
                    focusPolicy: Qt.NoFocus
                    text: "Render anyway"
                    onClicked: {
                        var path = missingWarnWindow.pendingOutputPath
                        missingWarnWindow.visible = false
                        renderSettings.startRenderCheckingOverwrite(path)
                    }
                }
            }
        }
    }
}
