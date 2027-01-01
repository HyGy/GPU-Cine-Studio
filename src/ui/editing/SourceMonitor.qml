import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
// qml6glsink spike (feature/qml6-gl-video-sink branch only) - renders
// straight into the QML scene graph instead of a native child X11 window.
// Requires GCS_TEST_API or just GCS_VIDEO_SINK=qml6glsink set when
// launching the app (see VideoEngine.cpp setupPipeline()).
import org.freedesktop.gstreamer.Qt6GLVideoItem 1.0
import "../components"

// Clip Monitor (Source Monitor), the first of the tabs of its place (EditingWorkspace)
Rectangle {
    id: sourceMonitor

    color: palette.window

    // Expose the video engine
    property alias videoEngine: clipVideoEngine

    // Leaving the workspace must not leave the clip playing (the Logging
    // workspace has its own, separate engine).
    onVisibleChanged: if (!visible) { seekBar.reset(); player.pause() }

    // Video engine for clip monitor
    VideoEngine {
        id: clipVideoEngine
        onError: function(message) {
            console.error("Clip video error:", message)
        }
        Component.onCompleted: {
            setDecoderPreference(Backend.preferredDecoder)
        }
    }

    // Connect decoder preference changes to clip VideoEngine
    Connections {
        target: Backend
        function onPreferredDecoderChanged() {
            clipVideoEngine.setDecoderPreference(Backend.preferredDecoder)
        }
    }

    // What is shown: a file, or a timeline (own or of another project).
    readonly property string timelineId: timelineView.timelineId
    readonly property var player: timelineId !== "" ? timelineView : clipVideoEngine
    readonly property var store: timelinePanel && timelinePanel.workspace ? timelinePanel.workspace.timelineStore : null
    signal wanted(bool timeline)                         // something is opened here: it has to be seen
    function openTimeline(id, autoPlay, seconds) {
        wanted(true)
        seekBar.reset()
        clipVideoEngine.pause()
        clip = null
        loadedItemId = "timeline:" + id
        timelineView.open(id, autoPlay, seconds === undefined ? -1 : seconds)
        if (timelineId === "") loadedItemId = ""
    }

    readonly property bool isStill: timelineId === "" && /\.(png|jpe?g|bmp|gif|tiff?|webp)$/i.test(clipVideoEngine.currentFile)

    // ------------------------------------------------------------------
    // The loaded bin item, its In / Out and the way to the timeline
    //
    // In / Out are frames of the SOURCE (the Out frame included), one pair per
    // bin item, kept in Backend for the run of the program.
    // ------------------------------------------------------------------
    property var workspaceRoot: null
    property string loadedItemId: ""
    property int marksRev: 0

    function openPath(itemId, path, autoPlay) {
        wanted(false)
        timelineView.close()
        clipVideoEngine.loadVideo(path, autoPlay)
        loadedItemId = itemId
    }

    function goTo(seconds) { seekBar.seekTo(seconds * 1000 + seekBar.frameMs / 2) }     // the frame that is shown then
    // The whole file, paused; what is shown already stays where it is.
    function showItem(itemId) {
        var whole = Backend.projectBinModel.virtualClip(itemId)
        if (whole.wholeFile) itemId = whole.sourceItemId        // the file above its clips in "Virtual"
        if (itemId === "") return
        wanted(false)
        if (itemId === loadedItemId && clip === null && timelineId === "") return
        var m = Backend.projectBinModel, path = m.data(m.indexFromItemId(itemId), ProjectBinModel.PathRole)
        if (path) openPath(itemId, path, false)
    }

    // A row of "Virtual > Timeline clips": only the clip's part of its source.
    // clip = ProjectBinModel.virtualClip() plus the row's id, else null. The monitor shows
    // only that part (range), or with wholeFile all of the file with the part drawn in it.
    property var clip: null
    property bool wholeFile: String(Backend.getSetting("monitor/wholeFile", false)) === "true"
    readonly property var range: wholeFile ? null : clip
    function setWholeFile(on) {
        clipVideoEngine.pause()
        clipParts.playing = null
        wholeFile = on
        Backend.setSetting("monitor/wholeFile", on)
        var ms = player.position
        if (range && (ms < range.off * 1000 - 1 || ms >= (range.off + range.dur) * 1000)) seekBar.seekTo(range.off * 1000)
    }
    function openClip(rowId) {
        var ref = Backend.projectBinModel.virtualClip(rowId)
        if (!ref.clipId || ref.clipKind === "title" || ref.clipKind === "timeline" || !ref.sourcePath) return
        openPath(ref.sourceItemId, ref.sourcePath, false)
        ref.rowId = rowId
        ref.dur = ref.len           // of the file: the clip can have a speed
        clip = ref
        if (range) seekBar.seekTo(ref.off * 1000)
        else clipParts.go(ref.off * 1000)
    }
    // trimmed or moved while it is shown
    function refreshRange() {
        if (!clip) return
        var ref = Backend.projectBinModel.virtualClip(clip.rowId)
        if (!ref.clipId) return
        ref.rowId = clip.rowId
        ref.dur = ref.len
        clip = ref
    }
    // (also from the other end of the bar: play from the start of the part)
    function play() {
        var ms = player.position
        if (timelineId !== "") {       // from the end: from the start again
            if (player.duration > 0 && ms >= player.duration - 1.5 * seekBar.frameMs) {
                seekBar.resume = true
                seekBar.seekTo(0)
            } else player.play()
            return
        }
        if (range && (ms < range.off * 1000 - 1 || ms >= (range.off + range.dur) * 1000 - 1.5 * seekBar.frameMs)) {
            seekBar.resume = true
            seekBar.seekTo(range.off * 1000)
        } else clipVideoEngine.play()
    }
    function goToStart() {
        if (range) seekBar.seekTo(range.off * 1000)
        else player.seek(0)
    }
    function stop() {
        if (!range) { player.stop(); return }
        seekBar.resume = false
        clipVideoEngine.pause()
        seekBar.seekTo(range.off * 1000)
    }
    // Playback ends at the part's end, on its last frame.
    Timer {
        interval: 10
        repeat: true
        running: sourceMonitor.range !== null && clipVideoEngine.playing
        onTriggered: {
            var end = (sourceMonitor.range.off + sourceMonitor.range.dur) * 1000
            if (clipVideoEngine.currentPosition() < end - 25) return
            clipVideoEngine.pause()
            seekBar.seekTo(end)
        }
    }
    // "Open Source in Clip Monitor" of a timeline clip: the whole source, the
    // clip's part marked.
    function openSource(itemId, path, offset, duration) {
        openPath(itemId, path, false)
        if (!isStill) {
            var i = Math.round(offset * sourceFps)
            Backend.setBinMarks(itemId, i, Math.max(i, Math.round((offset + duration) * sourceFps) - 1))
            seekBar.seekTo(offset * 1000)
        }
    }
    Connections {
        target: clipVideoEngine
        function onCurrentFileChanged() {
            timelineView.close()
            sourceMonitor.clip = null
            sourceMonitor.loadedItemId = Backend.projectBinModel.itemIdForPath(clipVideoEngine.currentFile)
        }
    }
    Connections {
        target: Backend
        function onBinMarksChanged() { sourceMonitor.marksRev++ }
    }

    readonly property alias parts: clipParts
    readonly property alias menu: monitorMenu
    ClipParts {
        id: clipParts
        itemId: sourceMonitor.timelineId === "" && !sourceMonitor.isStill ? sourceMonitor.loadedItemId : ""
        bar: seekBar
        clip: sourceMonitor.clip
        range: sourceMonitor.range
        fps: sourceMonitor.sourceFps
        activeTimeline: sourceMonitor.store ? sourceMonitor.store.activeId : ""
        timelinesOnly: root.stripesOfTimelines
    }
    function showRow(itemId) {
        if (itemId === "") return
        Backend.setItemExpanded("editing", itemId, true)        // (a file above its clips)
        workspaceRoot.revealInBin(itemId)
    }
    MonitorMenu { id: monitorMenu; objectName: "clipMonitorMenu"; parts: clipParts; selected: Backend.selectedProjectBinItemId; onShowRequested: function(id) { sourceMonitor.showRow(id) } }

    readonly property var marks: {
        var _ = marksRev
        return loadedItemId !== "" ? Backend.binMarks(loadedItemId) : [-1, -1]
    }
    readonly property bool canMark: loadedItemId !== "" && clip === null && !isStill && player.currentFile !== ""
    readonly property real sourceFps: {
        var _ = binRev
        if (timelineId !== "") {
            var own = store.rateOf(timelineId)
            if (own > 0) return own
        }
        var s = binValue(loadedItemId, ProjectBinModel.FrameRateRole)
        var v = parseFloat(s)
        if (!(v > 0)) {
            var p = String(Backend.getSetting("project/fps", "30")).split("/")
            v = parseFloat(p[0]) / (p.length > 1 ? parseFloat(p[1]) : 1)
        }
        if (!(v > 0)) return 30
        // "29.97" stands for 30000/1001 (see FrameRate.h)
        var n = [24, 30, 48, 60, 120]
        for (var i = 0; i < n.length; i++)
            if (Math.abs(v - n[i] * 1000 / 1001) < 0.0105) return n[i] * 1000 / 1001
        return v
    }
    // Whole length as a bin drag takes it (5 s when unknown).
    readonly property real wholeSeconds: {
        var _ = binRev
        var s = parseDurationSec(binValue(loadedItemId, ProjectBinModel.DurationRole))
        return s > 0 ? s : 5
    }
    readonly property int sourceFrames: Math.max(1, Math.floor(
        (player.duration > 0 ? player.duration / 1000 : wholeSeconds) * sourceFps + 0.5))

    // +1 ms: positions are whole milliseconds, cut down from the frame's time
    function frameAt(ms) {
        return Math.max(0, Math.min(sourceFrames - 1, Math.floor((ms + 1) * sourceFps / 1000)))
    }
    function positionFrame() {
        return frameAt(player.playing ? player.currentPosition() : player.position)
    }
    function setMarkIn(f) {
        if (!canMark) return
        Backend.setBinMarks(loadedItemId, f, marks[1] >= 0 && f > marks[1] ? -1 : marks[1])
    }
    function setMarkOut(f) {
        if (!canMark) return
        Backend.setBinMarks(loadedItemId, marks[0] >= 0 && f < marks[0] ? -1 : marks[0], f)
    }
    function markIn() { if (visible) setMarkIn(positionFrame()) }
    function markOut() { if (visible) setMarkOut(positionFrame()) }
    function clearMarks() { if (visible && canMark) Backend.setBinMarks(loadedItemId, -1, -1) }

    // {offset, duration} in seconds of what goes to the timeline.
    function sourcePart() {
        if (clip) return { offset: clip.off, duration: clip.dur }
        var i = canMark ? marks[0] : -1, o = canMark ? marks[1] : -1
        var from = i >= 0 ? i / sourceFps : 0
        var to = o >= 0 ? (o + 1) / sourceFps : Math.max(wholeSeconds, from + 1 / sourceFps)
        return { offset: from, duration: to - from }
    }
    readonly property bool canPlace: (loadedItemId !== "" || clip !== null) && player.currentFile !== ""
    function placeOptions() {
        var m = Backend.projectBinModel
        var idx = m.indexFromItemId(loadedItemId)
        var part = sourcePart()
        if (timelineId !== "") {
            var r = store.nestedPlacement(timelineId)
            if (!r.ok) return { refusal: r.reason, itemName: store.nestedName(timelineId) }
            // the whole of it: its exact length
            var all = !canMark || (marks[0] < 0 && marks[1] < 0)
            return Object.assign(r.clip, { ownStreams: true, sourceOffset: all ? 0 : part.offset,
                                           durationSeconds: all ? r.clip.nestedLength : Math.min(part.duration, r.clip.nestedLength - part.offset) })
        }
        if (clip)      // the streams of that clip, not of the whole source
            return { sourceItemId: clip.sourceItemId, itemName: clip.name, itemPath: clip.sourcePath,
                     sourceOffset: part.offset, durationSeconds: part.duration,
                     ownStreams: true, hasVideo: clip.hasVideo, hasAudio: clip.hasAudio }
        return { sourceItemId: loadedItemId, itemName: m.data(idx, ProjectBinModel.NameRole),
                 itemPath: m.data(idx, ProjectBinModel.PathRole),
                 sourceOffset: part.offset, durationSeconds: part.duration }
    }
    function insertAtPlayhead(part, atEnd) {
        if (!canPlace || !timelinePanel) return
        var o = placeOptions()
        if (part) { o.sourceOffset = part.offset; o.durationSeconds = part.duration }
        if (o.refusal) timelinePanel.showTimelineNotice("Cannot place it: " + o.refusal)
        else timelinePanel.insertAtPlayhead(o, atEnd === true)
    }

    // ---- the Transcript tab ----
    // (TranscriptTab.qml) For a file of the bin this monitor stands in the Project
    // Monitor's place, without the Clip Information.
    property bool big: false
    readonly property real frameMs: 1000 / sourceFps
    function step(ms) { seekBar.seekTo(Math.max(0, player.position + ms)) }
    function toggle() { if (player.playing) player.pause(); else play() }
    readonly property string transcriptFile: timelineId !== "" || isStill ? "" : Speech.plainPath(clipVideoEngine.currentFile)
    // seconds -> whole frames of the source, inside what is shown
    function framePart(from, to) {
        var lo = range ? Math.round(range.off * sourceFps) : 0, hi = range ? Math.round((range.off + range.dur) * sourceFps) : sourceFrames
        var a = Math.max(lo, Math.min(hi - 1, Math.floor(from * sourceFps + 0.001)))
        return { first: a, end: Math.max(a + 1, Math.min(hi, Math.ceil(to * sourceFps - 0.001))) }
    }
    function markPart(from, to) {
        if (!canMark) return
        var f = framePart(from, to), id = loadedItemId, old = [marks[0], marks[1]]
        if (old[0] === f.first && old[1] === f.end - 1) return
        root.transcripts.remember(transcriptFile, "Set In/Out", function() { Backend.setBinMarks(id, old[0], old[1]) })
        Backend.setBinMarks(id, f.first, f.end - 1)
    }
    // One of them alone; the other one stays as long as the order is right.
    function markOne(seconds, out) {
        if (!canMark) return
        var id = loadedItemId, old = [marks[0], marks[1]]
        var f = out ? framePart(Math.max(0, seconds - 0.5 / sourceFps), seconds).end - 1 : framePart(seconds, seconds).first
        if (old[out ? 1 : 0] === f) return
        root.transcripts.remember(transcriptFile, out ? "Set Out" : "Set In", function() { Backend.setBinMarks(id, old[0], old[1]) })
        if (out) setMarkOut(f)
        else setMarkIn(f)
    }
    function placePart(from, to, atEnd) {
        var f = framePart(from, to)
        insertAtPlayhead({ offset: f.first / sourceFps, duration: (f.end - f.first) / sourceFps }, atEnd)
    }

    // ------------------------------------------------------------------
    // Clip Information: which thing the panel describes
    //
    // The most recent selection wins. A timeline clip selection (also a
    // re-click of the already selected clip, see clipSelectionTouched)
    // sets infoMode "timeline", a bin pick sets "bin". With no timeline
    // selection the panel falls back to the last bin item.
    // ------------------------------------------------------------------
    property var timelinePanel: null
    property var timelineEngine: null
    property var formatTimecode: null
    property string infoMode: "bin"
    // Collapsed: only the header bar stays; app-wide (QSettings, like
    // monitor/showCanvasFrame), not per project.
    property bool infoCollapsed: {
        var v = Backend.getSetting("monitor/clipInfoCollapsed", false)
        return v === true || String(v) === "true"
    }
    // Height of the expanded box (px), app-wide like the collapsed flag.
    property int infoHeight: {
        var v = parseInt(Backend.getSetting("monitor/clipInfoHeight", 240))
        return v > 0 ? v : 240
    }
    readonly property int barH: 8
    readonly property int infoMinH: 60
    readonly property int videoMinH: 110
    // Largest box height that leaves the video area its minimum
    // (header 25 + seek bar 31 + controls 40 + bar + video min + 13 px of net spacing).
    readonly property real infoMaxH: Math.max(infoMinH, monCol.height - (31 + 40 + barH + videoMinH + 8))
    readonly property int infoShownH: Math.round(Math.max(infoMinH, Math.min(infoHeight, infoMaxH)))
    function setInfoCollapsed(c) {
        infoCollapsed = c
        Backend.setSetting("monitor/clipInfoCollapsed", c)
    }
    // One-line description shown in the collapsed header.
    readonly property string infoSummary: {
        var _ = binRev
        if (showingTimeline) return info.summary
        var id = chosenItem
        if (id === "") return ""
        if (timelineOf(id) !== "") return timelineRows.map(function(r) { return ["Timeline:", "Resolution:", "Frame Rate:", "Duration:"].indexOf(r.l) >= 0 ? r.v : "" })
                                                 .filter(function(v) { return v !== "" }).join(" \u00b7 ")
        var f = binFileRow(id).v
        return [f, binValue(id, ProjectBinModel.ResolutionRole), binValue(id, ProjectBinModel.DurationRole)].join(" \u00b7 ")
    }
    // Description of the selected timeline clip (see recomputeInfo()), or
    // null. Only maintained while infoMode is "timeline"; rebuilt (coalesced)
    // from the model's change signals, never from the playhead.
    property var info: null
    property int binRev: 0
    readonly property int infoFont: 10

    readonly property bool showingTimeline: infoMode === "timeline" && info !== null
    readonly property bool noSelection: !showingTimeline && Backend.selectedProjectBinItemId === ""
    readonly property int extraSelected: (timelinePanel && timelinePanel.selectedClipIds)
        ? Math.max(0, timelinePanel.selectedClipIds.length - 1) : 0
    readonly property string infoTitle: showingTimeline
        ? "Clip Information - Timeline (" + info.track + ")" : "Clip Information - Project Bin"
    readonly property var sections: showingTimeline ? info.sections : binSections
    readonly property var binSections: {
        var _ = binRev
        if (showingTimeline) return []
        return [{ title: "", rows: binRows(chosenItem) }]
    }

    readonly property var effectLabels: timelinePanel ? timelinePanel.effectLabels : ({})

    // the bin's selected row; the file itself for its row in "Virtual"
    readonly property string chosenItem: {
        var id = Backend.selectedProjectBinItemId, whole = id.indexOf("vtc:") === 0 ? Backend.projectBinModel.virtualClip(id) : null
        return whole && whole.wholeFile && whole.sourceItemId ? whole.sourceItemId : id
    }
    function showBinInfo() {
        infoMode = "bin"
        info = null
    }

    function scheduleRecompute() {
        if (infoMode === "timeline" && !infoTimer.running) infoTimer.start()
    }
    Timer { id: infoTimer; interval: 50; onTriggered: sourceMonitor.recomputeInfo() }

    Connections {
        target: sourceMonitor.timelinePanel
        ignoreUnknownSignals: true
        function onSelectedClipIdChanged() {
            if (sourceMonitor.timelinePanel.selectedClipId !== "") sourceMonitor.infoMode = "timeline"
            sourceMonitor.recomputeInfo()
        }
        function onClipSelectionTouched() {
            if (sourceMonitor.timelinePanel.selectedClipId === "") return
            sourceMonitor.infoMode = "timeline"
            sourceMonitor.recomputeInfo()
        }
        function onEffectsRevisionChanged() { sourceMonitor.scheduleRecompute() }
        function onTitleParamsRevisionChanged() { sourceMonitor.scheduleRecompute() }
    }
    Connections {
        target: sourceMonitor.timelinePanel ? sourceMonitor.timelinePanel.clipsModel : null
        ignoreUnknownSignals: true
        function onDataChanged() { sourceMonitor.scheduleRecompute() }
        function onRowsInserted() { sourceMonitor.scheduleRecompute() }
        function onRowsRemoved() { sourceMonitor.scheduleRecompute() }
        function onRowsMoved() { sourceMonitor.scheduleRecompute() }
        function onModelReset() { sourceMonitor.scheduleRecompute() }
    }
    Connections {
        target: Backend
        function onSelectedProjectBinItemIdChanged(itemId) { if (itemId === "") return; sourceMonitor.showBinInfo() }
        function onProxyInstallationChanged() { sourceMonitor.scheduleRecompute() }
    }
    Connections {
        target: Backend.cacheManager
        ignoreUnknownSignals: true
        function onProxyReady() { sourceMonitor.scheduleRecompute() }
    }
    Connections {
        target: Backend.projectBinModel
        ignoreUnknownSignals: true
        function onDataChanged() { sourceMonitor.binRev++; sourceMonitor.scheduleRecompute(); sourceMonitor.refreshRange() }
        function onRowsInserted() { sourceMonitor.binRev++; sourceMonitor.refreshRange() }
        function onRowsRemoved() { sourceMonitor.binRev++ }
        function onModelReset() { sourceMonitor.binRev++; sourceMonitor.scheduleRecompute() }
    }
    Connections {
        target: sourceMonitor.timelineEngine
        ignoreUnknownSignals: true
        function onReloadingAssetsChanged() { sourceMonitor.scheduleRecompute() }
    }

    // ------------------------------------------------------------------
    // helpers
    // ------------------------------------------------------------------
    function binValue(itemId, role) {
        if (!itemId) return "-"
        var idx = Backend.projectBinModel.indexFromItemId(itemId)
        if (!idx.valid) return "-"
        var value = Backend.projectBinModel.data(idx, role)
        return value || "-"
    }

    // "HH:MM:SS.cc" (MetadataExtractor::formatDuration) -> seconds, -1 if unknown.
    function parseDurationSec(s) {
        var m = /^(\d+):(\d+):(\d+)(?:[.,](\d+))?$/.exec(String(s))
        if (!m) return -1
        var frac = m[4] ? parseFloat("0." + m[4]) : 0
        return parseInt(m[1]) * 3600 + parseInt(m[2]) * 60 + parseInt(m[3]) + frac
    }

    // The project's (30-frame based) timecode, as the monitor and timeline
    // show it; +0.5 ms so a value sitting exactly on a frame boundary is not
    // floored into the previous frame by floating point noise.
    function tc(sec) {
        if (!formatTimecode) return sec.toFixed(2) + " s"
        return formatTimecode(Math.max(0, sec) * 1000 + 0.5)
    }
    function tcSec(sec) { return tc(sec) + " (" + sec.toFixed(1) + " s)" }

    function localPath(p) {
        var s = String(p || "")
        if (s.indexOf("file://") === 0) {
            s = s.substring(7)
            try { s = decodeURIComponent(s) } catch (e) {}
        }
        return s
    }
    function fileRow(p) {
        var f = localPath(p)
        if (!f) return { l: "File:", v: "-", elide: true }
        var i = f.lastIndexOf("/")
        return { l: "File:", v: f.substring(i + 1), sub: i >= 0 ? f.substring(0, i) : "", elide: true }
    }

    // The file of a bin item, whether it is loaded or not
    function binFileRow(itemId) {
        var p = binValue(itemId, ProjectBinModel.PathRole)
        return fileRow(p === "-" ? "" : p)
    }

    // A row of the Timelines tab: which timeline, else "".
    function timelineOf(itemId) { return itemId && itemId.indexOf("timeline:") === 0 ? itemId.substring(9) : "" }
    // Its rows. Not a binding: reading the open timeline writes to the store.
    property var timelineRows: []
    function readTimelineRows() {
        var id = timelineOf(Backend.selectedProjectBinItemId)
        if (id === "" || !store) { timelineRows = []; return }
        store.captureActive()
        timelineRows = store.infoRows(id, tcSec)
    }
    onBinRevChanged: Qt.callLater(readTimelineRows)
    Connections {
        target: Backend
        function onSelectedProjectBinItemIdChanged() { sourceMonitor.readTimelineRows() }
    }
    Connections {
        target: sourceMonitor.store
        ignoreUnknownSignals: true
        function onRevisionChanged() { Qt.callLater(sourceMonitor.readTimelineRows) }
    }

    // Bin mode: exactly the rows the panel always showed.
    function binRows(itemId) {
        var R = ProjectBinModel
        var ref = itemId ? Backend.projectBinModel.virtualClip(itemId) : ({})
        if (ref.clipId) return timelineClipRows(ref)
        if (timelineOf(itemId) !== "") return timelineRows
        return [
            binFileRow(itemId),
            { l: "Duration:", v: binValue(itemId, R.DurationRole) },
            { l: "Resolution:", v: binValue(itemId, R.ResolutionRole) },
            { l: "Frame Rate:", v: binValue(itemId, R.FrameRateRole) },
            { l: "Aspect Ratio:", v: binValue(itemId, R.AspectRatioRole) },
            { l: "Video Codec:", v: binValue(itemId, R.VideoCodecRole) },
            { l: "Audio Codec:", v: binValue(itemId, R.AudioCodecRole) },
            { l: "Bitrate:", v: binValue(itemId, R.BitrateRole) },
            { l: "Camera:", v: cameraOf(itemId) },
            { l: "Encoder:", v: binValue(itemId, R.EncoderRole) },
            { l: "Creation Time:", v: binValue(itemId, R.CreationTimeRole) }
        ]
    }

    // What recorded it, from the file itself (read the first time: onModelRead)
    function cameraOf(itemId) { return Cameras.modelOf(Speech.plainPath(binValue(itemId, ProjectBinModel.PathRole) || "")) }
    Connections { target: Cameras; function onModelRead() { sourceMonitor.binRev++; sourceMonitor.scheduleRecompute() } }

    // ... and of a row of "Virtual > Timeline clips". Out is the last frame.
    function timelineClipRows(ref) {
        var fps = parseFloat(binValue(ref.sourceItemId, ProjectBinModel.FrameRateRole))
        var rows = ref.part ? [] : [
            { l: "Timeline:", v: ref.timeline },
            { l: "Track:", v: ref.track },
            { l: "Start:", v: tc(ref.start) },
        ]
        if (ref.clipKind !== "title") {
            var frame = fps > 0 ? 1 / fps : 0
            rows.push({ l: "In:", v: tc(ref.off) })
            rows.push({ l: "Out:", v: tc(Math.max(ref.off, ref.off + ref.dur - frame)) })
        }
        rows.push({ l: "Length:", v: tcSec(ref.dur) })
        if (ref.clipKind === "timeline") rows.push({ l: "Source:", v: "Timeline" })
        else if (ref.clipKind !== "title") rows.push(fileRow(ref.sourcePath))
        else rows.push({ l: "Source:", v: "Title" })
        if (!ref.part) rows.push({ l: "Clip id:", v: ref.clipId })
        return rows
    }

    // Which variant preview uses for this item: the project-wide active
    // proxy setting plus this item's own status for it (the same inputs
    // BackendManager::computeProxyStep() uses to decide what to install).
    function proxyText(itemId) {
        var en = String(Backend.getSetting("project/proxyEnabled", false)) === "true"
        var active = String(Backend.proxyActiveVariant())
        var at = active.indexOf("@")
        var res = at < 0 ? "" : active.substring(0, at)
        var fmt = at < 0 ? "" : active.substring(at + 1)
        if (!en || res === "") return "Original"
        var cm = Backend.cacheManager
        var st = cm ? cm.getProxyStatus(itemId, res, fmt) : "none"
        if (st === "ready") return res + " (in use)"
        if (st === "generating" || st === "pending") return "Original (" + res + " " + st + ")"
        return "not available (Original used)"
    }

    function transitionLabel(nick) {
        var list = timelinePanel.availableTransitionTypes || []
        for (var i = 0; i < list.length; i++) if (list[i].nick === nick) return list[i].label
        return nick || "Dissolve"
    }

    // Builds `info` for the selected timeline clip (or null).
    function recomputeInfo() {
        var tp = timelinePanel
        if (infoMode !== "timeline" || !tp || tp.selectedClipId === "") { info = null; return }
        var m = tp.clipsModel
        var row = tp.findClipRowById(tp.selectedClipId)
        if (row < 0) { info = null; return }
        var c = m.get(row)
        var cid = c.clipId
        var pm = Backend.projectBinModel
        var isTitle = (c.clipKind || "") === "title"
        var isNested = c.clipKind === "timeline"
        var srcId = c.sourceItemId || ""
        var key = isNested ? c.timelineRef : srcId !== "" ? srcId : (c.itemPath || "")
        var st = c.startTime, dur = c.durationSeconds, off = c.sourceOffset || 0, sp = c.speed || 1, used = dur * sp
        var binIdx = srcId !== "" ? pm.indexFromItemId(srcId) : null
        var binOk = !!binIdx && binIdx.valid
        var itemType = binOk ? pm.data(binIdx, ProjectBinModel.TypeRole) : ""
        var isImage = itemType === "image"
        var audioOnly = !c.hasVideo && c.hasAudio && !isTitle
        var total = isNested ? (c.nestedLength || -1) : (binOk && !isTitle && !isImage)
            ? parseDurationSec(pm.data(binIdx, ProjectBinModel.DurationRole)) : -1
        var linkedId = c.linkedClipId || ""

        // one pass: link partner, transitions, other uses of the same source
        var partnerTrack = "", tIn = null, tOut = null, cands = []
        for (var i = 0; i < m.count; i++) {
            var o = m.get(i)
            var oid = o.clipId
            if (!oid) continue
            if (linkedId !== "" && oid === linkedId) partnerTrack = o.trackId
            if (o.hasTransition && o.transitionOriginalBId === cid && o.transitionDuration > 0)
                tIn = { type: o.transitionType, d: o.transitionDuration }
            if (total > 0 && (o.clipKind || "") !== "title") {
                var ok = o.clipKind === "timeline" ? o.timelineRef : (o.sourceItemId || "") !== "" ? o.sourceItemId : (o.itemPath || "")
                if (ok === key) {
                    var os = o.sourceOffset || 0
                    cands.push({ id: oid, link: o.linkedClipId || "", hv: !!o.hasVideo,
                                 s: os, e: os + o.durationSeconds * (o.speed || 1), ts: o.startTime })
                }
            }
        }
        if (c.hasTransition && c.transitionDuration > 0) tOut = { type: c.transitionType, d: c.transitionDuration }

        // usage of the source: this clip + others, linked A/V pairs counted once
        var usage = [], others = []
        if (total > 0) {
            usage.push({ s: off, e: Math.min(total, off + used), self: true })
            for (var k = 0; k < cands.length; k++) {
                var q = cands[k]
                if (q.id === cid || q.id === linkedId) continue
                if (!q.hv && q.link !== "") {
                    var partnerIsVideo = false
                    for (var j = 0; j < cands.length; j++)
                        if (cands[j].id === q.link && cands[j].hv) { partnerIsVideo = true; break }
                    if (partnerIsVideo) continue
                }
                usage.push({ s: q.s, e: Math.min(total, q.e), self: false })
                others.push(q)
            }
        }
        var usageTip = ""
        if (total > 0) {
            usageTip = "Source length " + tc(total) + "\nThis clip: " + tc(off) + " - " + tc(off + used)
            if (others.length === 0) usageTip += "\nNo other use of this source on the timeline"
            else {
                usageTip += "\nOther uses (" + others.length + "):"
                for (var u = 0; u < others.length && u < 12; u++)
                    usageTip += "\n  " + tc(others[u].s) + " - " + tc(others[u].e) + "  (at " + tc(others[u].ts) + ")"
                if (others.length > 12) usageTip += "\n  ... " + (others.length - 12) + " more"
            }
        }

        // ---- effects
        var fxs = []
        try { var raw = c.effects || ""; if (raw !== "" && raw !== "[]") fxs = JSON.parse(raw) } catch (e) {}
        var fxNames = []
        for (var f = 0; f < fxs.length; f++)
            fxNames.push((effectLabels[fxs[f].type] || fxs[f].type) + (fxs[f].enabled === false ? " (off)" : ""))
        var fxText = fxs.length === 0 ? "None" : (fxs.length + ": " + fxNames.join(", "))

        // ---- rows
        var R = ProjectBinModel
        var sections = []
        if (isTitle) {
            var txt = ""
            try { var tpar = JSON.parse(c.titleParams || "{}"); txt = String(tpar.text || "") } catch (e2) {}
            txt = txt.replace(/\s*\n\s*/g, " / ")
            if (txt.length > 60) txt = txt.substring(0, 57) + "..."
            sections.push({ title: "Title clip", rows: txt !== "" ? [{ l: "Text:", v: txt }] : [] })
        } else if (isNested) {
            var tl = store.nestedName(c.timelineRef)
            sections.push({ title: "Timeline clip", rows: tl !== "" || store.missingLinkOf(c.timelineRef) !== "" ? store.infoRows(c.timelineRef, tcSec) : [
                { l: "Timeline:", v: c.itemName + " (deleted)" },
                { l: "Duration:", v: tcSec(c.nestedLength || 0) }
            ] })
        } else {
            var rows = [fileRow(c.itemPath)]
            if (!isImage) rows.push({ l: "Duration:", v: binValue(srcId, R.DurationRole) })
            else rows.push({ l: "Duration:", v: "Still image" })
            if (!audioOnly) {
                rows.push({ l: "Resolution:", v: binValue(srcId, R.ResolutionRole) })
                if (!isImage) rows.push({ l: "Frame Rate:", v: binValue(srcId, R.FrameRateRole) })
                rows.push({ l: "Aspect Ratio:", v: binValue(srcId, R.AspectRatioRole) })
                if (!isImage) rows.push({ l: "Video Codec:", v: binValue(srcId, R.VideoCodecRole) })
            }
            if (!isImage) rows.push({ l: "Audio Codec:", v: binValue(srcId, R.AudioCodecRole) })
            rows.push({ l: "Bitrate:", v: binValue(srcId, R.BitrateRole) })
            if (!audioOnly && !isImage && cameraOf(srcId)) rows.push({ l: "Camera:", v: cameraOf(srcId) })
            rows.push({ l: "Encoder:", v: binValue(srcId, R.EncoderRole) })
            rows.push({ l: "Creation Time:", v: binValue(srcId, R.CreationTimeRole) })
            if (!audioOnly && !isImage && binOk) rows.push({ l: "Proxy:", v: proxyText(srcId) })
            sections.push({ title: "Source", rows: rows })
        }

        var trows = []
        var trackText = c.trackId + (linkedId !== "" && partnerTrack !== "" ? "  (linked to " + partnerTrack + ")" : "")
        trows.push({ l: "Track:", v: trackText })
        trows.push({ l: "Position:", v: tc(st) + " - " + tc(st + dur) })
        trows.push({ l: "Length:", v: tcSec(dur) })
        if (c.speed && c.speed !== 1) trows.push({ l: "Speed:", v: tp.speedText(c.speed) })
        if (!isTitle) {
            if (isImage) trows.push({ l: "Used part:", v: "Still image (no length limit)" })
            else if (total > 0) {
                trows.push({ l: "Used part:", v: tc(off) + " - " + tc(off + used) + " of " + tc(total), bar: true })
                var after = Math.max(0, total - (off + used))
                trows.push({ l: "Handles:", v: tcSec(off) + " before, " + tcSec(after) + " after" })
            } else trows.push({ l: "Used part:", v: tc(off) + " - " + tc(off + used) + " of -" })
        }
        trows.push({ l: "Effects:", v: fxText })
        var trText = []
        if (tIn) trText.push("In: " + transitionLabel(tIn.type) + ", " + tIn.d.toFixed(1) + " s")
        if (tOut) trText.push("Out: " + transitionLabel(tOut.type) + ", " + tOut.d.toFixed(1) + " s")
        if (trText.length) trows.push({ l: "Transition:", v: trText.join("; ") })
        var inside = isNested ? tp.workspace.timelineStore.nestedMissing(c.timelineRef, off, off + used).length : 0
        if (inside > 0) trows.push({ l: "Warning:", v: inside + (inside === 1 ? " source file" : " source files") + " missing inside it", warn: true })
        if (c.mediaMissing) trows.push({ l: "Warning:", v: "Source media file is missing", warn: true })
        sections.push({ title: "On timeline", rows: trows })

        function shortTc(v) { return tc(v).replace(/^00:00:/, "").replace(/^00:/, "") }
        var base = isTitle ? "Title" : localPath(c.itemPath).split("/").pop()
        var summary = base + " \u00b7 " + tc(st) + "-" + tc(st + dur)
        if (!isTitle && !isImage) summary += " \u00b7 used " + shortTc(off) + "-" + shortTc(off + used)
        info = { summary: summary, track: c.trackId, start: st, end: st + dur, off: off, speed: sp, total: total,
                 usage: usage, usageTip: usageTip, sections: sections }
    }

    ColumnLayout {
        id: monCol
        anchors.fill: parent
        anchors.margins: 5
        spacing: 5

        // Video display area: #1a1a1a around the picture, the picture's own
        // area black (as in the Project Monitor / Resolve's viewer) - the GL
        // item draws only the letterboxed picture.
        Rectangle {
            id: videoArea
            objectName: "clipMonitorSurround"
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: clipVideoEngine.glVideoSink ? "#1a1a1a" : "black"

            // qml6glsink spike: GstGLQt6VideoItem renders directly into
            // the QML scene graph - no native child window, no
            // GstVideoOverlay window-handle plumbing. Launch the app with
            // GCS_VIDEO_SINK=qml6glsink for this to actually take effect
            // (VideoEngine.cpp's setupPipeline() gates on that env var;
            // without it this item just sits here unused and VideoEngine
            // falls back to its normal xvimagesink/ximagesink path, which
            // has no QML item to render into and shows nothing here).
            GstGLQt6VideoItem {
                id: clipGLVideoItem
                anchors.fill: parent
                visible: clipVideoEngine.glVideoSink && sourceMonitor.timelineId === ""
                // itemInitialized only goes true once this item has a live
                // GL context (strictly later than Component.onCompleted) -
                // qml6glsink's NULL->READY transition fails outright if
                // wired up before that.
                onItemInitializedChanged: {
                    if (itemInitialized) clipVideoEngine.setGLVideoItem(clipGLVideoItem)
                }
                Component.onCompleted: {
                    if (itemInitialized) clipVideoEngine.setGLVideoItem(clipGLVideoItem)
                }
            }

            VideoUnavailableOverlay {
                glItem: clipGLVideoItem
                monitored: clipVideoEngine.glVideoSink && sourceMonitor.timelineId === ""
            }

            TimelinePreview {
                id: timelineView
                objectName: "clipMonitorTimeline"
                anchors.fill: parent
                store: sourceMonitor.store
                otherEngine: sourceMonitor.timelineEngine
            }

            Text {
                anchors.centerIn: parent
                text: sourceMonitor.player.currentFile ? "" : "No clip loaded"
                color: "#888888"
                z: 1
            }

            // What is said now (Transcript tab: Show on Monitors), on the picture
            TranscriptOverlay {
                objectName: "clipMonitorTranscript"
                readonly property var size: /(\d+)\D+(\d+)/.exec(clipVideoEngine.resolution)
                readonly property real shape: size && size[2] > 0 ? size[1] / size[2] : parent.width / Math.max(1, parent.height)
                anchors.centerIn: parent
                width: Math.min(parent.width, parent.height * shape)
                height: Math.min(parent.height, parent.width / shape)
                z: 1
                look: root.transcripts.look
                text: root.transcripts.onMonitors && sourceMonitor.transcriptFile !== "" ? (root.transcripts.revision, root.transcripts.textAt(clipVideoEngine.currentFile, clipVideoEngine.position / 1000 + 0.001, 0.98 / sourceMonitor.sourceFps)) : ""
            }
            // Dragging the picture drags the In-Out part onto a track, with
            // the same payload and drop code as a bin item.
            MouseArea {
                objectName: "clipMonitorPictureDrag"
                anchors.fill: parent
                z: 2
                enabled: sourceMonitor.canPlace && sourceMonitor.workspaceRoot !== null
                preventStealing: true
                property point pressAt
                TapHandler { acceptedButtons: Qt.RightButton; enabled: clipParts.itemId !== ""; onTapped: monitorMenu.popup() }
                function move(mouse) {
                    var p = mapToItem(sourceMonitor.workspaceRoot, mouse.x, mouse.y)
                    pictureProxy.x = p.x - (pictureProxy.width - 100)
                    pictureProxy.y = p.y - pictureProxy.height / 2
                }
                onPressed: function(mouse) {
                    pressAt = Qt.point(mouse.x, mouse.y)
                    move(mouse)
                }
                onPositionChanged: function(mouse) {
                    if (!pressed) return
                    move(mouse)
                    if (!pictureProxy.dragging && Math.hypot(mouse.x - pressAt.x, mouse.y - pressAt.y) > 5) {
                        var o = sourceMonitor.placeOptions()
                        pictureProxy.label = o.itemName
                        pictureProxy.payload = sourceMonitor.timelineId !== "" ? JSON.stringify({
                            clipKind: "timeline", timelineRef: sourceMonitor.timelineId, fromMonitor: true,
                            sourceOffset: o.sourceOffset, durationSeconds: o.durationSeconds
                        }) : JSON.stringify({
                            itemId: o.sourceItemId, itemName: o.itemName, itemPath: o.itemPath,
                            clipKind: "", sourceOffset: o.sourceOffset, durationSeconds: o.durationSeconds,
                            ownStreams: o.ownStreams === true,
                            hasAudio: o.ownStreams ? o.hasAudio : Backend.projectBinModel.itemHasAudio(o.sourceItemId),
                            hasVideo: o.ownStreams ? o.hasVideo : Backend.projectBinModel.itemHasVideo(o.sourceItemId),
                            fromMonitor: true
                        })
                        pictureProxy.dragging = true
                        pictureProxy.Drag.start()
                    }
                }
                onReleased: {
                    if (pictureProxy.dragging) {
                        pictureProxy.Drag.drop()
                        pictureProxy.dragging = false
                    }
                }
                onCanceled: {
                    if (pictureProxy.dragging) pictureProxy.Drag.cancel()
                    pictureProxy.dragging = false
                }
            }
            Item {
                id: pictureProxy
                property bool dragging: false
                property string payload: ""
                property string label: ""
                parent: sourceMonitor.workspaceRoot ? sourceMonitor.workspaceRoot : videoArea
                visible: dragging
                width: 800          // as the bin's drag proxy
                height: 40
                z: 10000
                Drag.dragType: Drag.Internal
                Drag.supportedActions: Qt.CopyAction
                Drag.keys: ["project-bin-clip"]
                Drag.hotSpot.x: width - 100
                Drag.hotSpot.y: height / 2
                Drag.mimeData: { "application/x-video-clip": payload }
                Rectangle {
                    anchors.right: parent.right
                    width: 200
                    height: parent.height
                    color: "#4a9eff"
                    opacity: (sourceMonitor.workspaceRoot && sourceMonitor.workspaceRoot.timelineDropActive) ? 0 : 0.7
                    radius: 4
                    Text {
                        anchors.centerIn: parent
                        width: parent.width - 10
                        text: pictureProxy.label
                        color: "white"
                        font.pixelSize: 12
                        elide: Text.ElideRight
                    }
                }
            }
        }

        // Position in the loaded clip (source time) / its length; drag to seek
        MonitorSeekBar {
            id: seekBar
            objectName: "clipMonitorSeekBar"
            Layout.fillWidth: true
            visible: !sourceMonitor.isStill
            engine: sourceMonitor.player
            formatTime: function(ms) { return sourceMonitor.tc(ms / 1000.0) }
            snapFrames: true
            rangeStart: sourceMonitor.range ? sourceMonitor.range.off * 1000 : 0
            rangeEnd: sourceMonitor.range ? (sourceMonitor.range.off + sourceMonitor.range.dur) * 1000 : -1
            frameMs: 1000 / sourceMonitor.sourceFps
            markStart: sourceMonitor.canMark && sourceMonitor.marks[0] >= 0
                       ? sourceMonitor.marks[0] * 1000 / sourceMonitor.sourceFps : -1
            markEnd: sourceMonitor.canMark && sourceMonitor.marks[1] >= 0
                     ? (sourceMonitor.marks[1] + 1) * 1000 / sourceMonitor.sourceFps : -1
            extraText: markStart >= 0 || markEnd >= 0
                       ? "In-Out " + sourceMonitor.tc(sourceMonitor.sourcePart().duration) : ""
            lanes: clipParts.lanes
            parts: clipParts.used.length
            keptParts: clipParts.allKept.length
            timelinesOnly: root.stripesOfTimelines
            onTimelinesOnlyToggled: root.setStripesOfTimelines(!root.stripesOfTimelines)
            canWhole: sourceMonitor.clip !== null
            whole: sourceMonitor.wholeFile
            onWholeToggled: sourceMonitor.setWholeFile(!sourceMonitor.wholeFile)
            onPartClicked: function(ms) { clipParts.playing = null; clipParts.go(ms) }
            onUsedClicked: sourceMonitor.showRow(clipParts.virtualRow())
            onMarkStartDragged: function(ms) {
                var f = sourceMonitor.frameAt(ms)
                sourceMonitor.setMarkIn(f)
                seekTo(f * frameMs)
            }
            // the handle sits after the Out frame
            onMarkEndDragged: function(ms) {
                var f = Math.max(0, Math.min(sourceMonitor.sourceFrames, Math.round(ms * sourceMonitor.sourceFps / 1000)) - 1)
                sourceMonitor.setMarkOut(f)
                seekTo(f * frameMs)
            }
        }

        // Playback controls for clip monitor
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            color: palette.window

            Row {
                // in the middle; a narrow panel moves it left, clear of the marks
                x: Math.max(0, Math.min((parent.width - width) / 2, marksRow.x - width - 8))
                anchors.verticalCenter: parent.verticalCenter
                spacing: parent.width < 270 ? 2 : 10

                Button {
                    icon.source: "qrc:/icons/media-skip-start.svg"
                    icon.color: enabled ? "#eff0f1" : "#6d6f73"
                    icon.width: 18
                    icon.height: 18
                    display: AbstractButton.IconOnly
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: "Go to start"
                    width: 35
                    height: 35
                    font.pixelSize: 14
                    enabled: sourceMonitor.player.currentFile
                    onClicked: sourceMonitor.goToStart()
                }

                Button {
                    icon.source: sourceMonitor.player.playing ? "qrc:/icons/media-pause.svg" : "qrc:/icons/media-play.svg"
                    icon.color: enabled ? "#eff0f1" : "#6d6f73"
                    icon.width: 18
                    icon.height: 18
                    display: AbstractButton.IconOnly
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: sourceMonitor.player.playing ? "Pause" : "Play"
                    width: 35
                    height: 35
                    font.pixelSize: 14
                    enabled: sourceMonitor.player.currentFile || Backend.selectedProjectBinItemId !== ""
                    onClicked: {
                        if (sourceMonitor.player.playing) {
                            sourceMonitor.player.pause()
                        } else if (sourceMonitor.player.currentFile) {
                            sourceMonitor.play()
                        } else if (Backend.selectedProjectBinItemId !== "") {
                            // Nothing loaded yet - a bin item is only
                            // selected (single click), not loaded
                            // (that's double-click's job). Pressing
                            // Play should load AND start it in one step.
                            var idx = Backend.projectBinModel.indexFromItemId(Backend.selectedProjectBinItemId)
                            var tl = sourceMonitor.timelineOf(Backend.selectedProjectBinItemId)
                            if (tl !== "") sourceMonitor.openTimeline(tl, true)
                            else if (idx.valid) {
                                var path = Backend.projectBinModel.data(idx, ProjectBinModel.PathRole)
                                if (path) sourceMonitor.openPath(Backend.selectedProjectBinItemId, path, true)
                            }
                        }
                    }
                }

                Button {
                    icon.source: "qrc:/icons/media-stop.svg"
                    icon.color: enabled ? "#eff0f1" : "#6d6f73"
                    icon.width: 18
                    icon.height: 18
                    display: AbstractButton.IconOnly
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: "Stop"
                    width: 35
                    height: 35
                    font.pixelSize: 14
                    enabled: sourceMonitor.player.currentFile
                    onClicked: sourceMonitor.stop()
                }
            }

            // In / Out and "Insert at playhead"
            Row {
                id: marksRow
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2
                component MarkButton: Button {
                    property string tip: ""
                    property string shortcutId: ""
                    width: 30
                    height: 30
                    padding: 4
                    icon.color: enabled ? "#eff0f1" : "#6d6f73"
                    icon.width: 18
                    icon.height: 18
                    display: AbstractButton.IconOnly
                    focusPolicy: Qt.NoFocus
                    Accessible.name: tip
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: tip + (shortcutId !== "" && Backend.shortcuts.revision >= 0 && Backend.shortcuts.displayText(shortcutId)
                                         ? " (" + Backend.shortcuts.displayText(shortcutId) + ")" : "")
                }
                PartButtons { objectName: "partButtons"; parts: clipParts; shortcutId: "play_in_out"; steps: marksRow.parent.width >= 400 }
                MarkButton {
                    objectName: "markInButton"
                    icon.source: "qrc:/icons/mark-in.svg"
                    tip: "Mark In: the part starts at this frame"; shortcutId: "mark_in"
                    enabled: sourceMonitor.canMark
                    onClicked: sourceMonitor.markIn()
                }
                MarkButton {
                    objectName: "markOutButton"
                    icon.source: "qrc:/icons/mark-out.svg"
                    tip: "Mark Out: this frame is the last one of the part"; shortcutId: "mark_out"
                    enabled: sourceMonitor.canMark
                    onClicked: sourceMonitor.markOut()
                }
                MarkButton {
                    objectName: "clearMarksButton"
                    icon.source: "qrc:/icons/mark-clear.svg"
                    tip: "Clear In and Out"; shortcutId: "clear_in_out"
                    enabled: sourceMonitor.canMark && (sourceMonitor.marks[0] >= 0 || sourceMonitor.marks[1] >= 0)
                    onClicked: sourceMonitor.clearMarks()
                }
                MarkButton {
                    objectName: "insertAtPlayheadButton"
                    icon.source: "qrc:/icons/insert-at-playhead.svg"
                    tip: "Insert at playhead, on the active track"
                    enabled: sourceMonitor.canPlace
                    onClicked: sourceMonitor.insertAtPlayhead()
                }
            }
        }

        // Splitter bar above the info box (ExtJS "mini" collapse): drag to
        // resize the box, tab in the middle collapses/expands it. Items
        // never take keyboard focus.
        Rectangle {
            id: infoBar
            visible: !sourceMonitor.big
            Layout.fillWidth: true
            Layout.preferredHeight: sourceMonitor.barH
            Layout.topMargin: -5
            z: 2
            color: barDrag.containsMouse || barDrag.pressed ? "#4a5056" : "#383d42"
            border.color: "#1d1d1d"
            border.width: 1

            MouseArea {
                id: barDrag
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.SizeVerCursor
                preventStealing: true
                property real pressY: 0
                property real grabOff: 0
                property bool moved: false
                function curY(mouse) { return mapToItem(sourceMonitor, mouse.x, mouse.y).y }
                onPressed: function(mouse) {
                    pressY = curY(mouse)
                    grabOff = pressY - infoBar.mapToItem(sourceMonitor, 0, 0).y
                    moved = false
                }
                onPositionChanged: function(mouse) {
                    if (!pressed) return
                    var y = curY(mouse)
                    if (!moved && Math.abs(y - pressY) < 3) return
                    // from the collapsed state only an upward drag opens the box
                    if (!moved && sourceMonitor.infoCollapsed && y > pressY) return
                    moved = true
                    // box height from the pointer: bar top = pointer - grab offset,
                    // the box starts 5 px below it and ends at the column bottom
                    var colBottom = monCol.y + monCol.height
                    var h = Math.round(Math.max(sourceMonitor.infoMinH,
                                Math.min(sourceMonitor.infoMaxH, colBottom - (y - grabOff) - 5)))
                    if (sourceMonitor.infoCollapsed) sourceMonitor.infoCollapsed = false
                    sourceMonitor.infoHeight = h
                }
                onReleased: {
                    if (moved) {
                        Backend.setSetting("monitor/clipInfoHeight", sourceMonitor.infoHeight)
                        Backend.setSetting("monitor/clipInfoCollapsed", sourceMonitor.infoCollapsed)
                    }
                }
            }

            Rectangle {
                id: infoTab
                anchors.centerIn: parent
                width: 40
                height: sourceMonitor.barH
                radius: 2
                color: tabMouse.containsMouse ? "#6b7380" : "#555b62"
                Text {
                    anchors.centerIn: parent
                    text: sourceMonitor.infoCollapsed ? "\u25b2" : "\u25bc"
                    color: tabMouse.containsMouse ? "white" : "#c8ccd0"
                    font.pixelSize: 6
                }
                MouseArea {
                    id: tabMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    Accessible.role: Accessible.Button
                    Accessible.name: sourceMonitor.infoCollapsed ? "Expand Clip Information" : "Collapse Clip Information"
                    Accessible.onPressAction: sourceMonitor.setInfoCollapsed(!sourceMonitor.infoCollapsed)
                    onClicked: sourceMonitor.setInfoCollapsed(!sourceMonitor.infoCollapsed)
                }
            }
        }

        // Collapsed: one-line title + summary under the bar.
        Rectangle {
            visible: sourceMonitor.infoCollapsed && !sourceMonitor.big
            Layout.fillWidth: true
            Layout.preferredHeight: 20
            color: palette.base
            border.color: palette.button
            border.width: 1
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 8
                Text {
                    Layout.maximumWidth: sourceMonitor.width * 0.5
                    text: sourceMonitor.infoTitle
                    color: "#4a9eff"; font.pixelSize: 11; font.bold: true
                    elide: Text.ElideRight
                }
                Text {
                    Layout.fillWidth: true
                    text: sourceMonitor.infoSummary
                    color: "#aaaaaa"; font.pixelSize: 10
                    elide: Text.ElideRight
                }
            }
        }

        // Clip Information Panel - describes the most recently selected
        // thing: a timeline clip (infoMode "timeline") or a project bin item
        // ("bin"). See recomputeInfo() / binRows() above.
        Rectangle {
            Layout.fillWidth: true
            visible: !sourceMonitor.infoCollapsed && !sourceMonitor.big
            Layout.preferredHeight: sourceMonitor.infoShownH
            Layout.minimumHeight: sourceMonitor.infoMinH
            // the bar sits in the old 5 px gap; the box starts under it
            Layout.topMargin: -sourceMonitor.barH
            // (it describes a timeline clip at times: only when it is about what the monitor shows)
            TapHandler { acceptedButtons: Qt.RightButton; enabled: clipParts.itemId !== "" && !sourceMonitor.showingTimeline; onTapped: monitorMenu.popup() }
            color: palette.base
            border.color: palette.button
            border.width: 1

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 4

                RowLayout {
                    id: infoHeader
                    Layout.fillWidth: true
                    Layout.minimumHeight: 20
                    spacing: 6
                    InfoTabs {
                        objectName: "clipInfoTabs"
                        Layout.fillWidth: true
                        titles: [sourceMonitor.infoTitle]
                    }
                    Text {
                        visible: sourceMonitor.showingTimeline && sourceMonitor.extraSelected > 0
                        text: "+" + sourceMonitor.extraSelected + " more selected"
                        color: "#f0b030"
                        font.pixelSize: 10
                    }
                }

                ScrollView {
                    id: infoScroll
                    visible: !sourceMonitor.infoCollapsed
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    // The bar overlays the content: reserve its width so it
                    // never covers text.
                    readonly property real contentW: availableWidth - 14
                    contentWidth: contentW
                    ScrollBar.vertical: ScrollBar {
                        id: infoVBar
                        policy: ScrollBar.AlwaysOn
                        parent: infoScroll
                        x: infoScroll.width - width
                        y: 0
                        width: 12
                        height: infoScroll.height
                        contentItem: Rectangle {
                            implicitWidth: 12
                            radius: 4
                            color: infoVBar.pressed ? "#9aa0a6" : "#6b7075"
                        }
                        background: Rectangle { color: "#1c1f22" }
                    }

                    // Source and timeline blocks side by side when the
                    // monitor is wide enough, stacked otherwise.
                    // (only while it is in view)
                    Loader {
                        width: infoScroll.contentW
                        active: sourceMonitor.visible && !sourceMonitor.big
                        sourceComponent: GridLayout {
                            id: infoGrid
                            readonly property bool wide: infoScroll.contentW >= 560
                            columnSpacing: 20
                            rowSpacing: 3

                            Text {
                                Layout.row: 0; Layout.column: 0
                                visible: sourceMonitor.noSelection
                                text: "No clip selected"
                                color: "#888888"; font.pixelSize: sourceMonitor.infoFont
                            }

                            Repeater {
                                id: infoSections
                                model: sourceMonitor.noSelection ? [] : sourceMonitor.sections
                                delegate: ColumnLayout {
                                    id: secDelegate
                                    required property var modelData
                                    required property int index
                                    // Stacked: the timeline block (the specific info) goes first. Only their places
                                    // change with the width: rows rebuilt during a resize crash Qt (QTBUG-110616).
                                    Layout.row: infoGrid.wide ? 0 : infoSections.count - 1 - index
                                    Layout.column: infoGrid.wide ? index : 0
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 1
                                    Layout.alignment: Qt.AlignTop
                                    spacing: 3

                                    Text {
                                        visible: !!secDelegate.modelData.title
                                        text: secDelegate.modelData.title || ""
                                        color: "#7aa7d9"; font.pixelSize: sourceMonitor.infoFont; font.bold: true
                                    }

                                    Repeater {
                                        model: secDelegate.modelData.rows
                                        delegate: ColumnLayout {
                                            id: rowDelegate
                                            required property var modelData
                                            Layout.fillWidth: true
                                            spacing: 2

                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: 10
                                                Text {
                                                    Layout.preferredWidth: 88
                                                    Layout.alignment: Qt.AlignTop
                                                    text: rowDelegate.modelData.l
                                                    color: "#aaaaaa"; font.pixelSize: sourceMonitor.infoFont
                                                }
                                                ColumnLayout {
                                                    Layout.fillWidth: true
                                                    spacing: 0
                                                    Text {
                                                        Layout.fillWidth: true
                                                        text: rowDelegate.modelData.v
                                                        color: rowDelegate.modelData.warn ? "#ff6060" : "white"
                                                        font.pixelSize: sourceMonitor.infoFont; font.bold: true
                                                        elide: rowDelegate.modelData.elide ? Text.ElideMiddle : Text.ElideNone
                                                        wrapMode: rowDelegate.modelData.elide ? Text.NoWrap : Text.Wrap
                                                    }
                                                    Text {
                                                        Layout.fillWidth: true
                                                        visible: !!rowDelegate.modelData.sub
                                                        text: rowDelegate.modelData.sub || ""
                                                        color: "#888888"; font.pixelSize: sourceMonitor.infoFont + 1
                                                        wrapMode: Text.WrapAnywhere
                                                    }
                                                }
                                            }

                                            // Usage bar: the whole source; this clip's used range
                                            // highlighted, other uses of the source fainter, a 1 px
                                            // marker for the playhead. Display only.
                                            Item {
                                                id: usageBar
                                                visible: !!rowDelegate.modelData.bar
                                                Layout.fillWidth: true
                                                Layout.leftMargin: 98
                                                Layout.preferredHeight: 9
                                                readonly property var inf: sourceMonitor.info
                                                readonly property real tpos: sourceMonitor.timelineEngine
                                                    ? sourceMonitor.timelineEngine.position / 1000.0 : -1

                                                Rectangle { anchors.fill: parent; color: "#2a2a2a"; border.color: "#444444"; border.width: 1 }
                                                Repeater {
                                                    model: usageBar.visible && usageBar.inf ? usageBar.inf.usage : []
                                                    delegate: Rectangle {
                                                        required property var modelData
                                                        readonly property real tot: usageBar.inf ? usageBar.inf.total : 1
                                                        x: Math.max(0, Math.min(usageBar.width - 2, modelData.s / tot * usageBar.width))
                                                        width: Math.max(2, Math.min(usageBar.width - x, (modelData.e - modelData.s) / tot * usageBar.width))
                                                        height: parent.height
                                                        color: modelData.self ? "#4a9eff" : "#4a9eff"
                                                        opacity: modelData.self ? 1.0 : 0.3
                                                        z: modelData.self ? 1 : 0
                                                    }
                                                }
                                                Rectangle {
                                                    // playhead inside this clip -> source position
                                                    readonly property bool inside: usageBar.inf !== null && usageBar.inf.total > 0
                                                        && usageBar.tpos >= usageBar.inf.start && usageBar.tpos < usageBar.inf.end
                                                    visible: usageBar.visible && inside
                                                    width: 1; height: parent.height + 4; y: -2; z: 2
                                                    color: "white"
                                                    x: inside ? Math.max(0, Math.min(usageBar.width - 1,
                                                        (usageBar.inf.off + (usageBar.tpos - usageBar.inf.start) * usageBar.inf.speed) / usageBar.inf.total * usageBar.width)) : 0
                                                }
                                                HoverHandler { id: usageHover }
                                                ToolTip.visible: usageHover.hovered && usageBar.inf !== null
                                                ToolTip.delay: 300
                                                ToolTip.text: usageBar.inf ? usageBar.inf.usageTip : ""
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
