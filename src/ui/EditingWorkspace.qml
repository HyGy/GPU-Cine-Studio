import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "editing"
import "colour"

Item {
    id: editingWorkspace
    focus: true

    property string editingItemId: ""
    property string timelineConfigPath: "timeline_config.json"
    property string selectedClipId: ""
    property alias timelinePanel: timelinePanel
    property alias mediaStallDialog: mediaStallDialog
    property alias timelineEngine: timelineEngine
    // qml6glsink spike only (feature/qml6-gl-video-sink branch) - lets the
    // test API script drive clipVideoEngine.loadVideo() directly instead
    // of needing a real click through AT-SPI.
    property alias sourceMonitor: sourceMonitor
    readonly property bool transcriptMonitorShown: transcriptTab.showsMonitor
    // For main.qml's runAction() (Play/Pause shortcut).
    property alias projectMonitor: projectMonitor
    // The Effect Stack (tests drive its toggle/move/remove directly).
    property alias effectInspectorPanel: effectInspectorPanel
    // Multi-timeline store (TimelineStore.qml): the project's timelines.
    property alias timelineStore: timelineStore

    // Flag to hide drag proxy when over timeline drop area
    property bool timelineDropActive: false

    // Keyboard shortcuts are not handled here any more: they all come from
    // the registry (Backend.shortcuts) and are dispatched focus-independently
    // by main.qml's runAction() - see plan_shortcuts.md.

    // Ends in-place text editing: keyboard focus back to this workspace
    // (a focus-out commits the field). Enter/Esc of the in-place fields and
    // a click outside the field use it.
    function releaseTextFocus() { Backend.shortcuts.releaseTextFocus() }

    // Length of one project frame in ms. project/fps may be "auto", a plain
    // number ("29.97") or a fraction ("30000/1001").
    function projectFrameMs() {
        var parts = String(Backend.getSetting("project/fps", "30")).split("/")
        var fps = parseFloat(parts[0]) / (parts.length > 1 ? parseFloat(parts[1]) : 1)
        if (!(fps > 0)) fps = 30
        return 1000.0 / fps
    }

    // Re-read the monitor's canvas-frame outline after Project Settings' OK.
    function refreshCanvasFrameSetting() {
        if (projectMonitor) projectMonitor.refreshCanvasFrameSetting()
    }

    Component.onCompleted: {
        // Typed edit front-end (src/core/edit/EditCommands.h) acts on
        // this timeline.
        Edit.attachTimeline(timelinePanel, editingWorkspace)
    }

    // Timeline alapállapotba állítása (betöltés előtt hívandó)
    function resetTimeline() {
        // Undoing across a project switch would restore the PREVIOUS
        // project's clips into the new one - clear before anything else.
        // A timeline switch inside the project keeps the histories: the
        // store has put the leaving timeline's away already.
        if (!timelineStore.switching && timelinePanel.clearUndoHistory) timelinePanel.clearUndoHistory()

        // Timeline engine leállítása (stop() már tartalmazza a seek(0)-t)
        if (timelineEngine) {
            timelineEngine.stop()
        }

        // Klipek törlése
        timelinePanel.clipsModel.clear()
        timelinePanel.subtitles.setRecords([])
        timelinePanel.setGradeRecords([])

        // Kijelölés törlése
        selectedClipId = ""
        timelinePanel.resetActiveTrack()

        // Master volume is project state; a reset returns to unity.
        timelinePanel.masterVolume = 1.0
        timelinePanel.rippleAllTracks = false

        // Az üres klip-listát is el kell juttatni a GES motorhoz, különben
        // az előző projekt klipjei a timeline motorban/preview-ban
        // megmaradnak addig, amíg valamilyen más szerkesztés (drag, split,
        // stb.) újra meg nem hívja updateTimelineEngine()-t.
        updateTimelineEngine()
    }

    // HH:MM:SS:FF at the project frame rate (projectFrameMs(): 25, 29.97 =
    // 30000/1001, 23.976, ...). Seconds are real (wall-clock) seconds, FF is
    // the frame within that second - for a fractional rate a second holds 29
    // or 30 (23 or 24) frames. The small epsilon absorbs the integer-ms
    // truncation of positions that sit exactly on a frame start.
    function formatTimecode(ms) {
        var fps = 1000.0 / projectFrameMs()
        var totalFrames = Math.max(0, Math.floor(ms * fps / 1000 + 0.05))
        var totalSeconds = Math.floor(totalFrames / fps + 1e-9)
        var frames = Math.max(0, totalFrames - Math.ceil(totalSeconds * fps - 1e-6))
        var seconds = totalSeconds % 60
        var totalMinutes = Math.floor(totalSeconds / 60)
        var minutes = totalMinutes % 60
        var hours = Math.floor(totalMinutes / 60)

        return (hours < 10 ? "0" : "") + hours + ":" +
               (minutes < 10 ? "0" : "") + minutes + ":" +
               (seconds < 10 ? "0" : "") + seconds + ":" +
               (frames < 10 ? "0" : "") + frames
    }

    // Mirrors the track rows' hide/mute flags into the GES engine.
    // Sent wholesale (not per-track) so a freshly loaded project can
    // never inherit the previous project's hidden/muted tracks.
    function pushTrackStatesToEngine() {
        if (!timelineEngine || !timelineEngine.setTrackStates) return
        timelineEngine.setTrackStates(timelinePanel.trackStatesForEngine())
        timelineEngine.setMasterVolume(timelinePanel.masterVolume)
    }

    // Clears every clip's "media missing" marker. A clip flagged missing on
    // a previous run may have been relinked or its drive reconnected since,
    // and TimelineEngine only signals clipMediaMissing for clips that are
    // ACTUALLY missing this time, so a clip that's fine now would otherwise
    // never get its marker cleared.
    function clearMediaMissingMarkers() {
        for (var ci = 0; ci < timelinePanel.clipsModel.count; ci++) {
            if (timelinePanel.clipsModel.get(ci).mediaMissing) {
                timelinePanel.clipsModel.setProperty(ci, "mediaMissing", false)
            }
        }
    }

    // The clip list handed to TimelineEngine.setClips().
    function buildClipsList() {
        var clipsList = []
        for (var i = 0; i < timelinePanel.clipsModel.count; i++) {
            var clip = timelinePanel.clipsModel.get(i)
            clipsList.push(timelineStore.engineClip(clip, {
                clipId: clip.clipId,
                trackId: clip.trackId,
                itemName: clip.itemName,
                itemPath: clip.itemPath,
                startTime: clip.startTime,
                durationSeconds: clip.durationSeconds,
                xPos: clip.xPos,
                sourceOffset: clip.sourceOffset || 0,
                speed: clip.speed || 1,
                hasVideo: clip.hasVideo || false,
                hasAudio: clip.hasAudio || false,
                hasTransition: clip.hasTransition || false,
                transitionDuration: clip.transitionDuration || 0,
                transitionType: clip.transitionType || "",
                transitionBorder: clip.transitionBorder || 0,
                transitionInvert: clip.transitionInvert || false,
                effects: timelineStore.engineEffects(clip),
                clipKind: clip.clipKind || "",
                titleParams: clip.titleParams || "",
                nestedClips: clip.clipKind === "timeline" ? timelineStore.nestedClipsOf(clip.timelineRef) : []
            }))
        }
        return clipsList
    }

    function updateTimelineEngine() {
        console.log("updateTimelineEngine: Building clips list...")
        clearMediaMissingMarkers()
        var clipsList = buildClipsList()
        // Per-track hide/mute must reach the engine BEFORE setClips():
        // setClips() re-asserts the engine's remembered state onto the
        // (possibly rebuilt) layers as part of its own commit, so pushing
        // first means a load/undo/redo needs no extra commit of its own.
        pushTrackStatesToEngine()
        console.log("updateTimelineEngine: Calling timelineEngine.setClips with", clipsList.length, "clips")
        timelineEngine.setClips(clipsList)
        console.log("updateTimelineEngine: setClips returned")
    }

    // Missing-media Retry / Relink: forget the engine's remembered
    // missing/unreadable results and rebuild the timeline from the current
    // clip list (same sequence as MediaStallDialog.onRetryRequested). Clips
    // whose media is still missing get their marker again via
    // clipMediaMissing.
    function retryMedia() {
        clearMediaMissingMarkers()
        Backend.refreshProxyInstallations()
        Backend.cancelPendingProxyInstallationChanged()   // the rebuild below covers it
        pushTrackStatesToEngine()
        timelineEngine.retryUnavailableMedia(buildClipsList())
    }

    // {itemPath, clipKind} of every clip of EVERY timeline (missing-media check).
    function timelineMediaPaths() {
        var out = []
        for (var i = 0; i < timelinePanel.clipsModel.count; i++) {
            var c = timelinePanel.clipsModel.get(i)
            out.push({ itemPath: c.itemPath || "", clipKind: c.clipKind || "" })
        }
        return out.concat(timelineStore.storedMediaPaths())
    }

    function getProjectJSON() {
        var clips = []
        for (var i = 0; i < timelinePanel.clipsModel.count; i++) {
            var clip = timelinePanel.clipsModel.get(i)
            clips.push({
                clipId: clip.clipId,
                trackId: clip.trackId,
                itemName: clip.itemName,
                itemPath: clip.itemPath,
                startTime: clip.startTime,
                durationSeconds: clip.durationSeconds,
                xPos: clip.xPos,
                sourceOffset: clip.sourceOffset || 0,
                hasVideo: clip.hasVideo || false,
                hasAudio: clip.hasAudio || false,
                hasTransition: clip.hasTransition || false, // Mentésnél is tároljuk
                transitionDuration: clip.transitionDuration || 0,
                transitionType: clip.transitionType || "",
                transitionBorder: clip.transitionBorder || 0,
                transitionInvert: clip.transitionInvert || false,
                transitionCutOffset: clip.transitionCutOffset !== undefined ? clip.transitionCutOffset : (clip.transitionDuration || 0) / 2.0,
                transitionOriginalBId: clip.transitionOriginalBId || "",
                transitionOriginalStartB: clip.transitionOriginalStartB || 0,
                transitionAudioTrimA: clip.transitionAudioTrimA || 0,
                linkGroupId: clip.linkGroupId || "",
                linkedClipId: clip.linkedClipId || "",
                isLinked: clip.isLinked || false,
                sourceItemId: clip.sourceItemId || "",
                waveformPath: clip.waveformPath || "",
                effects: clip.effects || "",
                clipKind: clip.clipKind || "",
                titleParams: clip.titleParams || ""
            })
            if (clip.speed && clip.speed !== 1) clips[clips.length - 1].speed = clip.speed
            if (clip.timelineRef) {     // another timeline as a clip
                clips[clips.length - 1].timelineRef = clip.timelineRef
                clips[clips.length - 1].nestedLength = clip.nestedLength || 0
                if (clip.nestedCut) clips[clips.length - 1].nestedCut = clip.nestedCut
            }
        }

        var tracks = []
        for (var i = 0; i < timelinePanel.tracksModel.count; i++) {
            var track = timelinePanel.tracksModel.get(i)
            tracks.push({
                trackId: track.trackId,
                type: track.type,
                name: track.name,
                disabled: track.disabled,
                hidden: track.hidden,
                muted: track.muted || false,
                volume: (track.volume !== undefined ? track.volume : 1.0),
                solo: (track.solo === true),
                pan: (track.pan !== undefined ? track.pan : 0.0),
                locked: track.locked
            })
        }

        var timelineState = {
            tracks: tracks,
            clips: clips,
            pixelsPerSecond: timelinePanel.pixelsPerSecond,
            totalSeconds: timelinePanel.totalSeconds,
            masterVolume: timelinePanel.masterVolume,
            rippleAllTracks: timelinePanel.rippleAllTracks
        }
        if (timelinePanel.subtitles.tracks.length > 0) timelineState.subtitles = timelinePanel.subtitles.records()
        if (timelinePanel.timelineGrade) timelineState.timelineGrade = timelinePanel.gradeRecords()

        return JSON.stringify(timelineState, null, 2)
    }

    // Property to store loading dialog reference
    property var currentLoadingDialog: null

    function loadProjectJSON(jsonString, loadingDialog) {
        currentLoadingDialog = loadingDialog || null

        try {
            var timelineData = JSON.parse(jsonString)

            if (currentLoadingDialog) {
                currentLoadingDialog.setStep("Resetting timeline...")
            }

            // Alapállapotba állítás betöltés előtt
            resetTimeline()

            // Master volume (default 1.0 for old files without it). Set AFTER
            // resetTimeline(), which returns it to unity.
            timelinePanel.masterVolume = (timelineData.masterVolume !== undefined ? timelineData.masterVolume : 1.0)
            timelinePanel.rippleAllTracks = (timelineData.rippleAllTracks === true)

            // Track-lista visszaállítása - korábban ez sosem történt meg,
            // a tracksModel mindig a hard-coded V2/V1/A1/A2 alapértéknél
            // maradt. Ha a mentett projekt más track-azonosítókat
            // használt (pl. V3/A3-at hozzáadtak), azok klipjei a
            // getTrackYPosition() ismeretlen trackId-re való 0 fallback-je
            // miatt a legfelső sávra rajzolódtak volna.
            if (timelineData.tracks && timelineData.tracks.length > 0) {
                timelinePanel.tracksModel.clear()
                for (var t = 0; t < timelineData.tracks.length; t++) {
                    var track = timelineData.tracks[t]
                    timelinePanel.tracksModel.append({
                        trackId: track.trackId,
                        type: track.type,
                        name: track.name || "",
                        disabled: track.disabled || false,
                        hidden: track.hidden || false,
                        muted: track.muted || false,
                        volume: (track.volume !== undefined ? track.volume : 1.0),
                        solo: (track.solo === true),
                        pan: (track.pan !== undefined ? track.pan : 0.0),
                        locked: track.locked || false
                    })
                }
            }

            // Active track (view state, not saved): default for the loaded track list.
            timelinePanel.resetActiveTrack()

            if (timelineData.clips) {
                for (var i = 0; i < timelineData.clips.length; i++) {
                    var clip = timelineData.clips[i]

                    if (currentLoadingDialog) {
                        currentLoadingDialog.setStep("Adding clip " + (i + 1) + "/" + timelineData.clips.length + ": " + clip.itemName)
                    }

                    timelinePanel.clipsModel.append({
                        clipId: clip.clipId,
                        trackId: clip.trackId,
                        itemName: clip.itemName,
                        itemPath: clip.itemPath,
                        startTime: clip.startTime,
                        durationSeconds: clip.durationSeconds,
                        xPos: clip.xPos,
                        sourceOffset: clip.sourceOffset || 0,
                        speed: clip.speed || 1,
                        hasVideo: clip.hasVideo,
                        hasAudio: clip.hasAudio,
                        hasTransition: clip.hasTransition || false,
                        transitionDuration: clip.transitionDuration || 0,
                        transitionType: clip.transitionType || "",
                        transitionBorder: clip.transitionBorder || 0,
                        transitionInvert: clip.transitionInvert || false,
                        transitionCutOffset: clip.transitionCutOffset !== undefined ? clip.transitionCutOffset : (clip.transitionDuration || 0) / 2.0,
                        transitionOriginalBId: clip.transitionOriginalBId || "",
                        transitionOriginalStartB: clip.transitionOriginalStartB || 0,
                        transitionAudioTrimA: clip.transitionAudioTrimA || 0,
                        linkGroupId: clip.linkGroupId || "",
                        linkedClipId: clip.linkedClipId || "",
                        isLinked: clip.isLinked || false,
                        sourceItemId: clip.sourceItemId || "",
                        // Re-queried live rather than trusting the saved
                        // value verbatim: a clip saved before its waveform
                        // finished generating (or before a cache folder was
                        // manually restored after the fact) serializes an
                        // empty waveformPath that would otherwise stay
                        // empty forever - onWaveformReady only updates it
                        // when CacheManager generates something fresh IN
                        // THIS session, which never fires for an item
                        // that's already "ready" on disk at load time.
                        waveformPath: (clip.sourceItemId && Backend.cacheManager)
                            ? (Backend.cacheManager.getWaveformPath(clip.sourceItemId) || clip.waveformPath || "")
                            : (clip.waveformPath || ""),
                        effects: clip.effects || "",
                        clipKind: clip.clipKind || "",
                        titleParams: clip.titleParams || "",
                        timelineRef: clip.timelineRef || "",
                        nestedLength: clip.nestedLength || 0,
                        nestedCut: clip.nestedCut || 0
                    })
                }
            }

            // The clip/transition index (TimelinePanel.rebuildClipIndex())
            // only updates on checkAllClipNeighbors() - without this call,
            // every delegate just created by the append loop above would
            // read a stale (pre-load, likely empty) index from its own
            // Component.onCompleted and show zero overlap for any
            // transition the loaded project actually has, until some
            // later edit happened to trigger a rebuild.
            timelinePanel.checkAllClipNeighbors()
            timelinePanel.subtitles.setRecords(timelineData.subtitles)
            timelinePanel.setGradeRecords(timelineData.timelineGrade)

            if (timelineData.pixelsPerSecond !== undefined) {
                timelinePanel.pixelsPerSecond = timelineData.pixelsPerSecond
            }
            // totalSeconds is now a derived readonly property (TimelinePanel.qml) -
            // computed from contentEndSeconds, which checkAllClipNeighbors()
            // above already refreshed from the just-loaded clips. The
            // project JSON still carries totalSeconds (getProjectJSON())
            // for file-format compatibility, but it's advisory only now.

            if (currentLoadingDialog) {
                currentLoadingDialog.setStep("Building timeline engine...")
            }

            // ProjectMonitor's "Active proxy" combo only refreshes itself
            // on Component.onCompleted (fires once, at app/component
            // creation - never again for a SECOND project loaded into the
            // same running session) and on live proxyReady/
            // proxyInstallationChanged signals (which never fire for
            // proxies that were already "ready" before this project
            // context existed - e.g. a manually-restored .cache folder,
            // or any project whose proxies were generated in an earlier
            // session). Without this, the combo silently shows stale
            // "Original (no proxy)" even though Settings' own copy of the
            // same list (populated the same way, but re-run every dialog-
            // open) correctly lists the available resolution.
            if (projectMonitor) projectMonitor.refreshActiveProxyModel()

            // The full build below resolves every asset fresh, so it
            // already reflects every proxy install/uninstall made up to
            // this moment (main.qml's loadProject() runs
            // refreshProxyInstallations() just before this; if its install
            // pass is still running, the engine parks the list below until
            // it ended). The pending (or, for a running pass, eventual)
            // coalesced proxyInstallationChanged would only trigger a
            // second, identical rebuild ~2 s later, so cancel it - and
            // invalidate the asset cache ourselves to keep what that
            // signal used to guarantee (no stale asset left over from a
            // previously open project). Installs after this point
            // schedule a new timer as usual.
            Backend.cancelPendingProxyInstallationChanged()
            timelineEngine.invalidateAssetCache()

            console.log("loadProjectJSON: Calling updateTimelineEngine...")
            updateTimelineEngine()
            console.log("loadProjectJSON: updateTimelineEngine returned, waiting for timelineReady signal")
        } catch(e) {
            console.error("Failed to load timeline JSON:", e)
            if (currentLoadingDialog) {
                currentLoadingDialog.addLog("Error: " + e.toString())
                currentLoadingDialog.close()
                currentLoadingDialog = null
            }
        }
    }

    // A recording's cleaned sound is there: the engine gets the clips with it (in place, CleanVoice.h).
    Connections {
        target: CleanVoice
        function onReady() { editingWorkspace.updateTimelineEngine() }
    }

    MediaStallDialog {
        id: mediaStallDialog
        objectName: "mediaStallDialog"
        engine: timelineEngine
        // Transient for the loading dialog (if open) so the window manager
        // keeps this one above it.
        transientParent: editingWorkspace.currentLoadingDialog
        onRetryRequested: {
            // Cancelled loading may have left proxies uninstalled (their
            // media was never resolved): pick them up again; the engine
            // parks the clip list below until that pass has finished.
            Backend.refreshProxyInstallations()
            Backend.cancelPendingProxyInstallationChanged()   // the build below covers it
            editingWorkspace.updateTimelineEngine()
        }
    }

    TimelineEngine {
        id: timelineEngine
        // "Pause proxy generation during playback" (CacheManager holds/suspends)
        onPlayingChanged: Backend.cacheManager.setPlaybackActive(timelineEngine.playing)
        onError: function(message) { console.error("Timeline error:", message) }
        // Safety net for a preview proxy the pipeline cannot play (or a
        // rebuild that never prerolls): the Backend reverts to the original
        // and triggers a rebuild - see BackendManager::handleProxyPlaybackFailure().
        onProxyPlaybackFailed: function(failingPath) { Backend.handleProxyPlaybackFailure(failingPath) }
        onProxyRebuildStuck: function() { Backend.handleProxyRebuildStuck() }
        Component.onCompleted: {
            setDecoderPreference(Backend.preferredDecoder)
            setProjectDir(Backend.getSetting("project/location", ""))
        }

        onClipMediaMissing: function(clipId) {
            for (var i = 0; i < timelinePanel.clipsModel.count; i++) {
                if (timelinePanel.clipsModel.get(i).clipId === clipId) {
                    timelinePanel.clipsModel.setProperty(i, "mediaMissing", true)
                    break
                }
            }
        }

        onClipDurationClamped: function(clipId, newDurationSeconds) {
            // The engine had to shorten this clip because its requested
            // duration ran past the source asset's real length - without
            // this, clipsModel (and therefore the timeline's drawn clip
            // width/drag range) would keep the longer, requested value
            // that never actually plays.
            for (var i = 0; i < timelinePanel.clipsModel.count; i++) {
                if (timelinePanel.clipsModel.get(i).clipId === clipId) {
                    console.log("Clip", clipId, "duration clamped to", newDurationSeconds, "s by engine")
                    timelinePanel.clipsModel.setProperty(i, "durationSeconds", newDurationSeconds)
                    break
                }
            }
            // The clip/transition/overlap index is keyed off durationSeconds
            // too (clipIndexByTrack entries carry it) - without a rebuild,
            // overlap/wall queries for this clip would use the old,
            // pre-clamp duration until some unrelated edit happened to
            // trigger one.
            Qt.callLater(timelinePanel.checkAllClipNeighbors)
        }

        onTimelineReady: {
            console.log("Timeline ready signal received")
            if (editingWorkspace.currentLoadingDialog) {
                editingWorkspace.currentLoadingDialog.setStep("Timeline ready!")
                editingWorkspace.currentLoadingDialog.finish()
                editingWorkspace.currentLoadingDialog = null
            }
        }

        onDecoderPreferenceApplied: {
            console.log("Decoder preference applied - repopulating timeline after pipeline rebuild")
            updateTimelineEngine()
        }
    }

    Connections {
        target: Backend
        function onPreferredDecoderChanged() {
            timelineEngine.setDecoderPreference(Backend.preferredDecoder)
        }
        // proxy_build_plan.md Part J.4.4: ges_asset_set_proxy() alone
        // changes nothing on screen - TimelineEngine's own asset cache and
        // its no-op/incremental fast paths would all otherwise conclude
        // "nothing changed" against the same clip list. reloadAssets()
        // forces the next setClips() call past all of that.
        function onProxyInstallationChanged() {
            timelineEngine.reloadAssets()
        }
        function onProxyRevertedToOriginal(sourcePath, reason) {
            console.warn("Proxy reverted:", reason)
        }
    }

    // "editing" (default), "effects" or "colour" - driven externally by main.qml's
    // Binding on currentWorkspace. Both layouts below are built at once
    // (visible/enabled toggled, not Loader-swapped) so the three shared
    // panels declared further down - ProjectBinPanel, ProjectMonitor,
    // TimelinePanel - can be reparented between them by a plain `parent:`
    // binding instead of being duplicated. Duplicating them would mean
    // duplicate undo stacks, duplicate GES-backed TimelinePanel state, and
    // (worse) a second native video child window fighting the first one
    // for the same GStreamer overlay handle - see VideoOutput.cpp's
    // parentChanged handling below for the one thing that reparenting
    // does NOT handle for free.
    property string layoutMode: "editing"

    // Colour layout: no timeline is shown (mini-timeline + thumbnail strip
    // instead), so the TimelinePanel is parked in this hidden slot. It stays
    // alive and keeps its models, selection and undo history - the engine
    // sync and the playhead come from the models/engine, not from the
    // panel's visibility.
    Item {
        id: hiddenTimelineSlot
        visible: false
        anchors.fill: parent
    }

    Item {
        anchors.fill: parent

        // ----- EDITING LAYOUT: bin+monitors over timeline+audio mixer -----
        SplitView {
            id: editingLayout
            anchors.fill: parent
            orientation: Qt.Vertical
            visible: editingWorkspace.layoutMode === "editing"
            enabled: visible

            SplitView {
                id: edTopRow
                SplitView.minimumHeight: 300
                SplitView.preferredHeight: 500
                orientation: Qt.Horizontal

                // Project Bin: collapses to the left (thin bar with a tab, like the
                // Audio Mixer / Transition panel); state and width app-wide.
                Item {
                    id: edBinSlot
                    property bool collapsed: {
                        var v = Backend.getSetting("editing/binCollapsed", false)
                        return v === true || String(v) === "true"
                    }
                    property int openWidth: {
                        var v = parseInt(Backend.getSetting("editing/binWidth", 320))
                        return v >= 250 ? v : 320
                    }
                    function setCollapsed(c) {
                        if (c === collapsed) return
                        if (c && width >= 250) { openWidth = Math.round(width); Backend.setSetting("editing/binWidth", openWidth) }
                        collapsed = c
                        SplitView.preferredWidth = c ? binBar.width : openWidth
                        Backend.setSetting("editing/binCollapsed", c)
                    }
                    SplitView.minimumWidth: collapsed ? binBar.width : 250
                    SplitView.maximumWidth: collapsed ? binBar.width : 100000
                    SplitView.preferredWidth: collapsed ? binBar.width : openWidth
                    Item {
                        id: edBinContent
                        anchors.left: parent.left
                        anchors.right: binBar.left
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        visible: !edBinSlot.collapsed
                    }
                    CollapseBar {
                        id: binBar
                        objectName: "binCollapse"
                        anchors.right: parent.right
                        height: parent.height
                        collapsed: edBinSlot.collapsed
                        collapseToLeft: true
                        what: "Project Bin"
                        onToggled: edBinSlot.setCollapsed(!edBinSlot.collapsed)
                    }
                }

                Rectangle {
                    SplitView.minimumWidth: 400
                    SplitView.fillWidth: true
                    color: "#1d1d1d"

                    SplitView {
                        id: edMonitorSplit
                        anchors.fill: parent
                        orientation: Qt.Horizontal

                        // Clip monitor's share of the width; kept when the
                        // window is resized and updated when a drag ends.
                        property real clipFraction: 0.5
                        onResizingChanged: {
                            if (!resizing && width > 0 && !clipMonSlot.collapsed)
                                clipFraction = clipMonSlot.width / width
                        }

                        // Clip Monitor: collapses to the right, towards the Project
                        // Monitor, which then gets the whole width (Resolve's single
                        // viewer); state app-wide, the width ratio is kept.
                        Item {
                            id: clipMonSlot
                            property bool collapsed: {
                                var v = Backend.getSetting("editing/clipMonitorCollapsed", false)
                                return v === true || String(v) === "true"
                            }
                            function setCollapsed(c) {
                                if (c === collapsed) return
                                collapsed = c
                                Backend.setSetting("editing/clipMonitorCollapsed", c)
                                SplitView.preferredWidth = Qt.binding(function() {
                                    return clipMonSlot.collapsed ? clipBar.width
                                         : Math.round(edMonitorSplit.clipFraction * edMonitorSplit.width)
                                })
                            }
                            SplitView.minimumWidth: collapsed ? clipBar.width : 200
                            SplitView.maximumWidth: collapsed ? clipBar.width : 100000
                            SplitView.preferredWidth: collapsed ? clipBar.width : Math.round(edMonitorSplit.clipFraction * edMonitorSplit.width)
                            CollapseBar {
                                id: clipBar
                                objectName: "clipMonitorCollapse"
                                anchors.right: parent.right
                                height: parent.height
                                collapsed: clipMonSlot.collapsed
                                collapseToLeft: true      // bar on its right edge (like the bin): ◀ hides, ▶ shows
                                what: "Clip Monitor / Transition / Title / Transcript"
                                onToggled: clipMonSlot.setCollapsed(!clipMonSlot.collapsed)
                            }
                            // Clip Monitor | Transition | Title | Transcript: the settings of what was
                            // clicked (a transition) or double-clicked (a title) on the timeline; the
                            // text of the clip or file that was chosen last.
                            Rectangle { anchors { left: parent.left; right: clipBar.left; top: parent.top; bottom: parent.bottom } color: palette.window; visible: !clipMonSlot.collapsed }
                            TabBar {
                                id: monitorTabs
                                objectName: "monitorTabs"
                                anchors { left: parent.left; right: clipBar.left; top: parent.top; leftMargin: 5; rightMargin: 5; topMargin: 5 }
                                height: 25
                                visible: !clipMonSlot.collapsed
                                background: Rectangle { color: "#1a1c1f" }
                                // Its thing is no longer selected: the monitor is back. (called later: an edit may select it again)
                                function leaveTransition() { if (timelinePanel.selectedTransitionId === "" && currentIndex === 1) currentIndex = 0 }
                                function leaveTitle() { if (!titleInspectorPanel.clipMode && currentIndex === 2) currentIndex = 0 }
                                Connections {
                                    target: timelinePanel
                                    function onSelectedTransitionIdChanged() {
                                        if (timelinePanel.selectedTransitionId !== "") monitorTabs.currentIndex = 1
                                        else Qt.callLater(monitorTabs.leaveTransition)
                                    }
                                }
                                Connections {
                                    target: titleInspectorPanel
                                    function onClipModeChanged() { if (!titleInspectorPanel.clipMode) Qt.callLater(monitorTabs.leaveTitle) }
                                }
                                Connections {
                                    target: sourceMonitor
                                    function onWanted(timeline) {
                                        if (monitorTabs.currentIndex === 3 && !timeline) transcriptTab.opened()
                                        else monitorTabs.currentIndex = 0
                                    }
                                }
                                component MonitorTab : TabButton {
                                    id: tb
                                    implicitHeight: 25
                                    width: implicitWidth       // as wide as its text
                                    leftPadding: 14; rightPadding: 14
                                    focusPolicy: Qt.NoFocus
                                    contentItem: Text {
                                        text: tb.text
                                        font.pixelSize: 12
                                        font.bold: tb.checked
                                        color: tb.checked ? "white" : "#8a8f96"
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                        elide: Text.ElideRight
                                    }
                                    background: Rectangle {
                                        color: tb.checked ? palette.button : "#1a1c1f"
                                        Rectangle { width: parent.width; height: 2; color: "#4a9eff"; visible: tb.checked }
                                    }
                                }
                                MonitorTab { objectName: "monitorTabClip"; text: "Clip Monitor" }
                                MonitorTab { objectName: "monitorTabTransition"; text: "Transition" }
                                MonitorTab { objectName: "monitorTabTitle"; text: "Title" }
                                MonitorTab { objectName: "monitorTabTranscript"; text: "Transcript" }
                            }
                            TransitionPanel {
                                anchors { left: parent.left; right: clipBar.left; top: monitorTabs.bottom; bottom: parent.bottom; margins: 5 }
                                visible: !clipMonSlot.collapsed && monitorTabs.currentIndex === 1
                                timelinePanel: timelinePanel; workspace: editingWorkspace
                            }
                            Item {
                                id: edTitleSlot
                                anchors { left: parent.left; right: clipBar.left; top: monitorTabs.bottom; bottom: parent.bottom }
                                visible: !clipMonSlot.collapsed && monitorTabs.currentIndex === 2
                            }
                            TranscriptTab {
                                id: transcriptTab
                                objectName: "transcriptTab"
                                anchors { left: parent.left; right: clipBar.left; top: monitorTabs.bottom; bottom: parent.bottom }
                                active: editingWorkspace.visible && editingWorkspace.layoutMode === "editing" && !clipMonSlot.collapsed && monitorTabs.currentIndex === 3
                                visible: active
                                monitor: sourceMonitor
                                timeline: timelinePanel
                                timelineEngine: timelineEngine
                                workspace: editingWorkspace
                            }
                            Item {
                                id: clipMonPlace
                                anchors { left: parent.left; right: clipBar.left; top: monitorTabs.bottom; bottom: parent.bottom }
                                visible: !clipMonSlot.collapsed && monitorTabs.currentIndex === 0
                            }
                            SourceMonitor {
                                id: sourceMonitor
                                parent: big ? transcriptMonitorPlace : clipMonPlace
                                anchors.fill: parent
                                // Moved in a turn of its own: the choice that asks for it also rebuilds the
                                // Clip Information, and Qt 6.4's layouts crash when they get a new size
                                // while the rows of a Repeater in them are being taken away.
                                Timer {
                                    interval: 0
                                    running: sourceMonitor.big !== transcriptTab.showsMonitor
                                    onTriggered: sourceMonitor.big = transcriptTab.showsMonitor
                                }
                                timelinePanel: timelinePanel
                                timelineEngine: timelineEngine
                                formatTimecode: editingWorkspace.formatTimecode
                                workspaceRoot: editingWorkspace
                            }
                        }
                        Item {
                            id: edMonitorSlot
                            SplitView.minimumWidth: 200
                            SplitView.fillWidth: true
                            // Transcript Monitor: the picture of the file whose text is read
                            Rectangle {
                                objectName: "transcriptMonitor"
                                anchors.fill: parent
                                z: 5            // over the Project Monitor
                                visible: transcriptTab.showsMonitor
                                color: palette.window
                                MouseArea { anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.AllButtons; onWheel: function(w) { w.accepted = true } }
                                Rectangle {
                                    id: transcriptMonitorHead
                                    anchors { left: parent.left; right: parent.right; top: parent.top; margins: 5 }
                                    height: 25
                                    color: "#6b4e12"
                                    Text {
                                        objectName: "transcriptMonitorTitle"
                                        anchors { fill: parent; leftMargin: 8; rightMargin: 8 }
                                        horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                                        elide: Text.ElideMiddle
                                        textFormat: Text.PlainText
                                        text: "Transcript Monitor: " + transcriptTab.name
                                        color: "white"; font.pixelSize: 12
                                    }
                                }
                                Item { id: transcriptMonitorPlace; anchors { left: parent.left; right: parent.right; top: transcriptMonitorHead.bottom; bottom: parent.bottom } }
                            }
                        }
                    }
                }
            }

            SplitView {
                id: edBottomRow
                SplitView.minimumHeight: 200
                SplitView.preferredHeight: 300
                orientation: Qt.Horizontal

                Item {
                    id: edTimelineSlot
                    SplitView.minimumWidth: 400
                    SplitView.fillWidth: true
                }

                Rectangle {
                    id: rightPanel
                    objectName: "rightPanel"
                    // Collapsible to the right like the Clip Information box: a thin bar
                    // with a tab stays; collapsed state and width are app-wide (QSettings).
                    readonly property int barW: 10
                    property bool collapsed: {
                        var v = Backend.getSetting("editing/rightPanelCollapsed", false)
                        return v === true || String(v) === "true"
                    }
                    property int openWidth: {
                        var v = parseInt(Backend.getSetting("editing/rightPanelWidth", 270))
                        return v >= 150 ? v : 270
                    }
                    function setCollapsed(c) {
                        if (c === collapsed) return
                        if (c && width >= 150) { openWidth = Math.round(width); Backend.setSetting("editing/rightPanelWidth", openWidth) }
                        collapsed = c
                        SplitView.preferredWidth = c ? barW : openWidth
                        Backend.setSetting("editing/rightPanelCollapsed", c)
                    }
                    SplitView.minimumWidth: collapsed ? barW : 150
                    SplitView.maximumWidth: collapsed ? barW : 100000
                    SplitView.preferredWidth: collapsed ? barW : openWidth
                    color: palette.window
                    border.color: "#1d1d1d"
                    border.width: 1

                    // the bar on the left edge with the collapse / expand tab
                    CollapseBar {
                        id: rightBar
                        objectName: "rightPanelBar"
                        x: 0; y: 0
                        width: rightPanel.barW
                        height: parent.height
                        collapsed: rightPanel.collapsed
                        collapseToLeft: false
                        what: "Audio Mixer"
                        onToggled: rightPanel.setCollapsed(!rightPanel.collapsed)
                    }

                    ColumnLayout {
                        visible: !rightPanel.collapsed
                        anchors.fill: parent; anchors.margins: 5; anchors.leftMargin: rightPanel.barW + 2; spacing: 5
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 25
                            color: palette.button
                            Text { anchors.centerIn: parent; text: "Audio Mixer"; color: "white"; font.pixelSize: 12 }
                        }
                        AudioMixerPanel { Layout.fillWidth: true; Layout.fillHeight: true; timelinePanel: timelinePanel; workspace: editingWorkspace }
                    }
                }
            }
        }

        // ----- EFFECTS LAYOUT: browser+preview+inspector over bin+timeline -----
        SplitView {
            id: effectsLayout
            anchors.fill: parent
            orientation: Qt.Vertical
            visible: editingWorkspace.layoutMode === "effects"
            enabled: visible

            SplitView {
                SplitView.minimumHeight: 300
                SplitView.preferredHeight: 500
                orientation: Qt.Horizontal

                EffectBrowserPanel {
                    id: effectBrowserPanel
                    SplitView.minimumWidth: 220
                    SplitView.preferredWidth: 280
                    selectedClipId: editingWorkspace.selectedClipId
                    timelinePanel: timelinePanel
                    workspaceRoot: editingWorkspace
                }

                Item {
                    id: fxMonitorSlot
                    SplitView.minimumWidth: 400
                    SplitView.fillWidth: true
                }

                EffectInspectorPanel {
                    id: effectInspectorPanel
                    effectCatalog: effectBrowserPanel.categories
                    // Widened per explicit user request ("majdnem a
                    // duplája is elférne") - only preferredWidth, not
                    // minimumWidth: raising the minimum would raise the
                    // whole row's hard floor (sum of all three panels'
                    // minimums) and make SplitView overflow on smaller
                    // windows instead of gracefully compressing: the
                    // fxMonitorSlot in the middle is the fillWidth item,
                    // so it absorbs this panel's extra preferred width
                    // with no risk, and the user can still drag the
                    // splitter handle back down.
                    SplitView.minimumWidth: 260
                    SplitView.preferredWidth: 580
                    selectedClipId: editingWorkspace.selectedClipId
                    timelinePanel: timelinePanel
                    timelineEngine: timelineEngine
                }
            }

            SplitView {
                SplitView.minimumHeight: 200
                SplitView.preferredHeight: 300
                orientation: Qt.Horizontal

                // No bin slot here on purpose - the Project Bin isn't
                // needed in the Effects layout (titles are created in the
                // Logging/Editing bin; this layout only edits whatever
                // clip is already selected on the timeline), so
                // fxTimelineSlot just takes the whole row.
                Item {
                    id: fxTimelineSlot
                    SplitView.minimumWidth: 400
                    SplitView.fillWidth: true
                }
            }
        }
    }

    // ----- COLOUR LAYOUT: monitor+scopes / mini-timeline+thumbnails / nodes+inspector -----
    ColourLayout {
        id: colourLayout
        anchors.fill: parent
        visible: editingWorkspace.layoutMode === "colour"
        enabled: visible
        active: visible
        timelinePanel: timelinePanel
        timelineEngine: timelineEngine
        formatTimecode: editingWorkspace.formatTimecode
        projectMonitor: projectMonitor
        timelineStore: editingWorkspace.timelineStore
        objectTask: root.objectTask
        onObjectEditRequested: function(id, seconds) { root.editObject(colourLayout.maskOverlay.panel.file, id, seconds) }
    }
    property alias colourLayout: colourLayout

    Binding {
        target: timelinePanel.clipboard
        property: "colourOps"
        value: colourLayout.gradeOps
    }
    Binding {
        target: timelinePanel.clipboard
        property: "colourMode"
        value: editingWorkspace.layoutMode === "colour"
    }

    // ----- SHARED PANELS - declared once, reparented by layoutMode -----
    ProjectBinPanel {
        id: projectBinPanel
        workspaceRoot: editingWorkspace
        clipVideoEngine: sourceMonitor.videoEngine
        clipMonitor: sourceMonitor
        onItemPicked: { sourceMonitor.showBinInfo(); Qt.callLater(transcriptTab.pickBin) }
        editingItemId: editingWorkspace.editingItemId
        onEditingItemIdChanged: editingWorkspace.editingItemId = editingItemId
        // Always the editing-layout slot - effectsLayout has no bin slot
        // at all (see its own comment), so this stays parked here,
        // invisible, whenever layoutMode is "effects".
        parent: edBinContent
        anchors.fill: parent
    }

    TitleInspectorPanel {
        id: titleInspectorPanel
        objectName: "titlePanel"
        parent: edTitleSlot
        anchors.fill: parent
        selectedClipId: editingWorkspace.selectedClipId
        timelinePanel: timelinePanel
        timelineEngine: timelineEngine
        objectStore: root.objects
        onObjectEditRequested: function(file, id, seconds) { root.editObject(file, id, seconds) }
    }
    readonly property var titleFollow: titleInspectorPanel.follow
    // The settings of the title that was double-clicked (timeline or bin).
    function showTitlePanel() {
        root.currentWorkspace = "Editing"
        clipMonSlot.setCollapsed(false)
        monitorTabs.currentIndex = 2
    }

    // Editing layout only: resize the panes so the picture shown in the
    // Project Monitor is pictureW x pictureH logical px (aspect must match
    // the canvas). The monitor's chrome (everything around the video item)
    // is taken from live geometry. Moves the Clip/Project Monitor divider
    // (shrinking the Project Bin down to its minimum if needed) and the
    // top/bottom divider; if the target does not fit it is scaled down
    // (aspect kept) to the largest size that does, never breaking minimums.
    // Returns the picture size {w, h} that was aimed at.
    function fitProjectMonitorTo(pictureW, pictureH) {
        if (layoutMode !== "editing" || pictureW <= 0 || pictureH <= 0) return null
        var slotW = edMonitorSlot.width, slotH = edMonitorSlot.height
        var chromeW = slotW - projectMonitor.videoAreaWidth
        var chromeH = slotH - projectMonitor.videoAreaHeight
        var hTop = edTopRow.width - edBinSlot.width - edMonitorSplit.width        // handle thickness
        var hIn = edMonitorSplit.width - clipMonSlot.width - slotW                // handle thickness
        var hV = editingLayout.height - edTopRow.height - edBottomRow.height
        var binMin = edBinSlot.SplitView.minimumWidth
        var clipMin = clipMonSlot.SplitView.minimumWidth
        // Largest slot the window can give.
        var maxSlotW = edTopRow.width - binMin - hTop - clipMin - hIn
        var maxRowH = editingLayout.height - edBottomRow.SplitView.minimumHeight - hV
        var maxSlotH = slotH + (maxRowH - edTopRow.height)
        var s = Math.min(1, (maxSlotW - chromeW) / pictureW, (maxSlotH - chromeH) / pictureH)
        if (s <= 0) return null
        var pw = s < 1 ? Math.floor(pictureW * s) : pictureW
        var ph = s < 1 ? Math.floor(pictureH * s) : pictureH
        var needW = pw + chromeW
        // Vertical: top row height.
        var rowH = Math.max(edTopRow.SplitView.minimumHeight,
                            Math.min(maxRowH, edTopRow.height + (ph + chromeH - slotH)))
        // Horizontal: keep the bin width if the clip monitor stays >= its
        // minimum, else take the missing width from the bin.
        var bin = edBinSlot.width
        var splitW = edTopRow.width - bin - hTop
        var clipW = splitW - hIn - needW
        if (clipW < clipMin) {
            bin = Math.max(binMin, bin - (clipMin - clipW))
            splitW = edTopRow.width - bin - hTop
            clipW = Math.max(clipMin, splitW - hIn - needW)
        }
        edBinSlot.SplitView.preferredWidth = bin
        edMonitorSplit.clipFraction = clipW / splitW
        // A manual handle drag may have replaced the item's preferredWidth
        // binding with a plain value; re-establish it so the ratio rules.
        clipMonSlot.SplitView.preferredWidth = Qt.binding(function() {
            return clipMonSlot.collapsed ? clipBar.width : Math.round(edMonitorSplit.clipFraction * edMonitorSplit.width)
        })
        edTopRow.SplitView.preferredHeight = rowH
        return { w: pw, h: ph }
    }

    ProjectMonitor {
        id: projectMonitor
        timelineEngine: timelineEngine
        formatTimecode: editingWorkspace.formatTimecode
        updateTimelineEngine: editingWorkspace.updateTimelineEngine
        workspace: editingWorkspace
        parent: editingWorkspace.layoutMode === "effects" ? fxMonitorSlot
              : editingWorkspace.layoutMode === "colour" ? colourLayout.monitorSlot : edMonitorSlot
        anchors.fill: parent
    }

    TimelinePanel {
        id: timelinePanel
        timelineEngine: timelineEngine
        updateTimelineEngine: editingWorkspace.updateTimelineEngine
        formatTimecode: editingWorkspace.formatTimecode
        selectedClipId: editingWorkspace.selectedClipId
        workspace: editingWorkspace
        onSelectedClipIdChanged: editingWorkspace.selectedClipId = selectedClipId
        parent: editingWorkspace.layoutMode === "effects" ? fxTimelineSlot
              : editingWorkspace.layoutMode === "colour" ? hiddenTimelineSlot : edTimelineSlot
        anchors.fill: parent
    }

    TimelineStore {
        id: timelineStore
        workspace: editingWorkspace
    }

    // ---- between the timeline, the Project Bin and the Clip Monitor ----
    function openTimeline(timelineId) {
        if (timelineStore.activeId === timelineId) return true
        var foreign = timelineStore.notOwn(timelineId)
        if (foreign) {      // looked at, not edited
            if (layoutMode === "editing" && timelineStore.items.has(timelineId)) playInClipMonitor(timelineId, -1)
            else timelinePanel.showTimelineNotice(foreign.message)
            return false
        }
        var r = timelineStore.switchTo(timelineId, null)
        if (!r.ok) timelinePanel.showTimelineNotice("Cannot switch timeline: " + r.message)
        return r.ok
    }
    // ... with the playhead at `seconds` (< 0: where it was left there).
    function openTimelineAt(timelineId, seconds) {
        if (!openTimeline(timelineId)) {
            if (sourceMonitor.timelineId === timelineId && seconds >= 0) sourceMonitor.openTimeline(timelineId, false, seconds)
            return
        }
        if (seconds < 0) return
        Qt.callLater(function() { timelineEngine.seek(Math.round(seconds * 1000)) })
    }
    function editTimeline(timelineId) { if (openTimeline(timelineId)) root.currentWorkspace = "Editing" }
    function playInClipMonitor(timelineId, seconds) {
        root.currentWorkspace = "Editing"
        clipMonSlot.setCollapsed(false)
        sourceMonitor.openTimeline(timelineId, seconds < 0, seconds)
    }
    // Timelines of other projects (TimelineStore.links)
    function linkTimeline() { root.linkDialog.pick("") }
    function locateLink(linkId) { root.linkDialog.pick(linkId) }
    function loadLink(linkId) { root.loadLinkedTimelines([linkId]) }
    function removeLink(linkId) {
        var r = timelineStore.removeLink(linkId)
        if (!r.ok) timelinePanel.showTimelineNotice(r.message)
        return r.ok ? "" : r.message
    }
    function showClipOnTimeline(timelineId, clipId) {
        if (!openTimeline(timelineId)) return
        root.currentWorkspace = "Editing"
        // after the switch restored the timeline's own view
        Qt.callLater(timelinePanel.revealClip, clipId)
    }
    function revealInBin(itemId) {
        if (itemId === "") return
        root.currentWorkspace = "Editing"
        edBinSlot.setCollapsed(false)
        projectBinPanel.reveal(itemId)
    }
    // ... and in the Clip Monitor, as after a click on it (root.showInOtherBin())
    function showBinItem(itemId) {
        revealInBin(itemId)
        clipMonSlot.setCollapsed(false)
        if (Backend.projectBinModel.virtualClip(itemId).clipId) sourceMonitor.openClip(itemId)
        else sourceMonitor.showItem(itemId)
    }
    // The source file of a timeline clip: selected in the bin and, as after a
    // double click there, in the Clip Monitor (with its transcript), but paused.
    function selectSource(clipId) {
        var itemId = timelinePanel.sourceItemOf(clipId)
        if (itemId === "") return
        revealInBin(itemId)
        clipMonSlot.setCollapsed(false)
        sourceMonitor.showItem(itemId)
    }
    // The source file of a timeline clip in the Logging workspace: selected in its bin and in its monitor,
    // paused on the picture at the playhead (the clip's first one when the playhead is not on it).
    function selectSourceInLogging(clipId) {
        var itemId = timelinePanel.sourceItemOf(clipId), c = timelinePanel.clipTiming(clipId)
        if (itemId === "" || !c) return
        var inside = timelineEngine.position / 1000 - c.startTime
        if (inside < 0 || inside >= c.durationSeconds) inside = 0
        root.openInLogging(itemId, -1, c.sourceOffset + inside * c.speed)
    }
    // A line of a transcript (Find in Transcripts): its file in the Clip Monitor
    // there, paused; or where the timeline has it.
    function showSaid(itemId, seconds) {
        revealInBin(itemId)
        clipMonSlot.setCollapsed(false)
        sourceMonitor.showItem(itemId)
        sourceMonitor.goTo(seconds)
    }
    function showHeard(seconds) {
        root.currentWorkspace = "Editing"
        openTimelineAt(timelineStore.activeId, seconds)
    }
    function showClipInVirtual(clipId) {
        Backend.projectBinModel.setTimelineClips(timelineStore.virtualClipData())
        revealInBin(Backend.projectBinModel.virtualClipItemId(timelineStore.activeId, clipId))
    }
    // Transcripts are made in Logging: the first of the files is shown there, every
    // one that has no text yet is transcribed, one after the other.
    function transcribe(files, seconds) {
        if (files.length === 0) return
        root.openInLogging(Backend.projectBinModel.itemIdForPath(files[0]), 1, seconds === undefined ? -1 : seconds)
        if (!root.transcripts.ask(files)) root.showAiModels(root.transcripts.single && root.transcripts.modelItem ? root.transcripts.modelItem.modelId : "speech")
    }
    function filesOfClips(ids) {
        var out = [], m = Backend.projectBinModel
        ids.forEach(function(id) {
            var item = timelinePanel.sourceItemOf(id)
            if (item === "" || !m.itemHasAudio(item)) return
            var p = m.data(m.indexFromItemId(item), ProjectBinModel.PathRole)
            if (out.indexOf(p) < 0) out.push(p)
        })
        return out
    }
    function transcribeClips(clipId, ids) {
        var files = filesOfClips([clipId].concat(ids))
        if (files.length === 0) return
        var row = timelinePanel.findClipRowById(clipId)
        // (at the clip's first picture, if the first file is this clip's)
        transcribe(files, filesOfClips([clipId])[0] === files[0] && row >= 0 ? timelinePanel.clipsModel.get(row).sourceOffset || 0 : -1)
    }
    function transcribeBinItem(itemId) {
        var m = Backend.projectBinModel, path = m.data(m.indexFromItemId(itemId), ProjectBinModel.PathRole)
        transcribe([path])
    }
    // Of a folder of the bin; "" = of the whole bin.
    function filesOfFolder(folderId) {
        var m = Backend.projectBinModel
        return m.fileItemsForCheck().filter(function(f) { return (folderId === "" || m.ancestorIds(f.itemId).indexOf(folderId) >= 0) && m.itemHasAudio(f.itemId) && !/\.(png|jpe?g|bmp|gif|tiff?|webp)$/i.test(f.path) })
                .map(function(f) { return f.path })
    }

    function filesWithoutText() { return filesOfFolder("").filter(function(f) { return !Speech.has(f) && f !== root.transcripts.running && !root.transcripts.waiting(f) }) }
    // the files that are heard on the open timeline and have no text yet
    function transcribeTimeline() {
        var files = timelinePanel.subtitles.without()
        if (files.length === 0) timelinePanel.showTimelineNotice("Every clip that is heard on this timeline has a transcript.")
        else transcribeAll(files)
        return files.length
    }
    function transcribeAll(files) {
        var t = root.transcripts
        if (!t.ask(files || filesWithoutText())) root.showAiModels(t.single && t.modelItem ? t.modelItem.modelId : "speech")
    }

    function openSourceOfClip(clipId) {
        var itemId = timelinePanel.sourceItemOf(clipId)
        var row = timelinePanel.findClipRowById(clipId)
        if (itemId === "" || row < 0) return
        var c = timelinePanel.clipsModel.get(row), m = Backend.projectBinModel
        root.currentWorkspace = "Editing"
        clipMonSlot.setCollapsed(false)
        sourceMonitor.openSource(itemId, m.data(m.indexFromItemId(itemId), ProjectBinModel.PathRole),
                                 c.sourceOffset || 0, c.durationSeconds * (c.speed || 1))
    }

    // "Virtual > Timeline clips" mirrors the timelines: one update after the
    // changes of an edit (a drag changes the model all the time: after it).
    Timer {
        id: virtualClipsTimer
        interval: 60
        onTriggered: Backend.projectBinModel.setTimelineClips(timelineStore.virtualClipData())
    }
    Connections {
        target: timelinePanel.clipsModel
        function onDataChanged() { virtualClipsTimer.restart() }
        function onRowsInserted() { virtualClipsTimer.restart() }
        function onRowsRemoved() { virtualClipsTimer.restart() }
        function onRowsMoved() { virtualClipsTimer.restart() }
        function onModelReset() { virtualClipsTimer.restart() }
    }
    Connections {
        target: timelineStore
        function onRevisionChanged() { virtualClipsTimer.restart() }
        function onActiveIdChanged() { virtualClipsTimer.restart() }
        function onSuppressCaptureChanged() { virtualClipsTimer.restart() }
    }
    Component.onDestruction: Backend.projectBinModel.setTimelineClips("[]")
}
