import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs
import QtQuick.Window
import QtQml 
import VideoEditor 1.0
import "components"
import "colour"

ApplicationWindow {
    id: root
    visible: true
    visibility: Window.Maximized
    width: 1280
    height: 720
    // projectIdentityRevision is a manual binding trigger: setSetting()
    // emits no change signal, so without it a Save As (or a Project
    // Settings rename) leaves the old project name in the title bar.
    title: "GPU Cine Studio - " + Backend.appVersion + (isProjectOpen && projectIdentityRevision >= 0
           ? " - " + Backend.getSetting("project/name", "Untitled") : "")

    color: "#202326"

    property string currentWorkspace: "Logging"
    property string missingDecoderName: ""
    property int projectIdentityRevision: 0
    // Effects shares EditingWorkspace's instance (same StackLayout index,
    // same timeline/undo stack/project bin) with a different layout - so
    // anything gated on "am I looking at the live timeline" must include
    // all three tab names, not just "Editing". (Colour shows no timeline, only
    // a mini-timeline + thumbnail strip, but the engine, undo stack and
    // playback shortcuts are the same - see isColourWorkspace.)
    readonly property bool isTimelineWorkspace: currentWorkspace === "Editing" || currentWorkspace === "Effects"
                                                || currentWorkspace === "Colour"
    readonly property bool isColourWorkspace: currentWorkspace === "Colour"

    // The stripes under the clip monitors: only what the timelines use, or the kept In-Out parts too.
    property bool stripesOfTimelines: String(Backend.getSetting("monitor/stripesOfTimelines", false)) === "true"
    function setStripesOfTimelines(on) { stripesOfTimelines = on; Backend.setSetting("monitor/stripesOfTimelines", on) }

    // Projekt állapot változó
    // The keyboard for a workspace; a popup that is open (e.g. a question at the
    // start, while the workspace still loads) keeps it until it is closed.
    property Item focusLater: null
    function popupHasFocus() {
        for (var i = root.activeFocusItem; i; i = i.parent) if (i === Overlay.overlay) return true
        return false
    }
    function focusWorkspace(item) {
        focusLater = popupHasFocus() ? item : null
        if (!focusLater) item.forceActiveFocus()
    }
    onActiveFocusItemChanged: if (focusLater && !popupHasFocus()) Qt.callLater(function() { if (focusLater) focusWorkspace(focusLater) })

    property bool isProjectOpen: false

    // Set right where the cache gets (re-)initialized for a project that's
    // being opened/imported (loadProject()/commitKdenliveImport()), before
    // the timeline has actually finished loading. loadingDialog's
    // onVisibleChanged below fires the actual proxy-backfill check once it
    // closes (i.e. once TimelineEngine.timelineReady has fired) - that's
    // the earliest point registration (CacheManager) AND the timeline's
    // clip list are both guaranteed ready to query. Cleared on load
    // failure so a failed open never fires the check on stale/empty state.
    property bool pendingProxyBackfillCheck: false

    // Missing source media (MediaAvailability / MissingMediaDialog). The
    // check starts right after the project bin is loaded and runs in
    // parallel with the timeline build; when the loading dialog closes, the
    // missing-media dialog (if anything is missing) comes first and the
    // proxy-backfill prompt follows once it is closed.
    property bool awaitingMissingAtLoad: false
    // Timelines whose kept undo history did not match the project file at the last load.
    property var historyRefused: []
    property string mediaStatusText: ""
    Timer { id: mediaStatusTimer; interval: 6000; onTriggered: root.mediaStatusText = "" }

    // clips: [{itemPath, clipKind}] - the timeline's clip list.
    function startMediaCheck(clips) {
        var mav = Backend.mediaAvailability
        var map = new Map()
        var items = Backend.projectBinModel.fileItemsForCheck()
        for (var i = 0; i < items.length; i++) {
            var p = items[i].path
            var e = map.get(p)
            if (!e) { e = { path: p, itemIds: [], size: -1, clipCount: 0 }; map.set(p, e) }
            e.itemIds.push(items[i].itemId)
            if (e.size < 0 && items[i].size > 0) e.size = items[i].size
        }
        for (var c = 0; c < clips.length; c++) {
            var raw = clips[c].itemPath
            if (!raw || clips[c].clipKind === "title") continue
            var lp = mav.localPath(String(raw))
            if (lp === "") continue
            var ce = map.get(lp)
            if (!ce) { ce = { path: lp, itemIds: [], size: -1, clipCount: 0 }; map.set(lp, ce) }
            ce.clipCount++
        }
        var entries = []
        map.forEach(function(v) { entries.push(v) })
        mav.check(entries)
    }

    function liveTimelineClips() {
        return editingWorkspaceLoader.item ? editingWorkspaceLoader.item.timelineMediaPaths() : []
    }

    // Called when the loading dialog has closed after an open/import.
    function afterLoadMediaCheck() {
        if (!root.isProjectOpen) return
        if (root.historyRefused.length > 0) {      // its close continues here
            historyRefusedDialog.names = root.historyRefused
            root.historyRefused = []
            historyRefusedDialog.open()
            return
        }
        var store = root.timelineStoreRef
        if (store && store.links.size > 0 && !store.linksFollowed) {
            store.linksFollowed = true
            store.followLinked()
            if (store.linksChangedAtOpen.length > 0)
                root.showMediaStatus("Changed in their own projects since this one was saved: " + store.linksChangedAtOpen.join(", ") + ". The new version is shown.")
        }
        if (Backend.mediaAvailability.checking) {
            root.awaitingMissingAtLoad = true
            return
        }
        if (Backend.mediaAvailability.missingCount > 0) {
            missingMediaDialog.present(true)
        } else {
            root.checkMissingTimelineProxies()
        }
    }

    // File menu / Project Bin chip.
    function openMissingMediaDialog() {
        if (!root.isProjectOpen) return
        root.startMediaCheck(root.liveTimelineClips())
        missingMediaDialog.present(false)
    }

    function showMediaStatus(text) {
        root.mediaStatusText = text
        mediaStatusTimer.restart()
    }

    Connections {
        target: Backend.mediaAvailability
        function onCheckFinished() {
            var ids = []
            var m = Backend.mediaAvailability.missing
            for (var i = 0; i < m.length; i++)
                for (var j = 0; j < m[i].itemIds.length; j++) ids.push(m[i].itemIds[j])
            Backend.projectBinModel.setMissingItems(ids)
            if (root.awaitingMissingAtLoad) {
                root.awaitingMissingAtLoad = false
                root.afterLoadMediaCheck()
            }
        }
        function onDialogRequested() { root.openMissingMediaDialog() }
    }

    // Jelzi, hogy a takarítás sikeresen befejeződött, mehet a kilépés
    property bool isSafeToQuit: false

    // --- Autosave / crash recovery (plan_autosave.md) ---
    property string autosaveBaseline: ""      // key of the last saved/loaded state
    property bool autosaveBaselineValid: false
    property string autosaveLastWritten: ""   // key of the last autosave written
    property string autosaveStatusText: ""    // e.g. "Autosaved 14:32:05"
    property bool autosaveEnabled: true
    property int autosaveIntervalSec: 60
    property bool quitConfirmed: false

    Component.onCompleted: {
        Backend.checkStartupWarnings()
        Qt.callLater(root.maybeShowCodecDialog)
        Updates.checkAtStart()
        Backend.shortcuts.attachWindow(root)
        var av = Backend.getSetting("autosave/enabled", true)
        root.autosaveEnabled = (av === true || String(av) === "true")
        var ai = parseInt(Backend.getSetting("autosave/intervalSec", 60))
        if (isNaN(ai)) ai = 60
        root.autosaveIntervalSec = Math.max(10, Math.min(3600, ai))
    }

    // ---- Modal "switching proxy" overlay ---------------------------------
    // beginProxySwitch() opens a window-wide modal popup IMMEDIATELY, then
    // (after a short timer so the popup is painted first) runs applyFn - the
    // synchronous setSetting()+Backend.refreshProxyInstallations() work - and
    // keeps the popup up until the rebuilt timeline can show a picture again:
    //   applying    -> applyFn running; if it reports "no rebuild scheduled"
    //                  the popup closes at once (nothing will ever signal)
    //   waitInstall -> waiting for the coalesced Backend.proxyInstallationChanged
    //   rebuilding  -> reloadAssets() running; closes on
    //                  TimelineEngine.previewReady (first preroll after the
    //                  rebuild; reloadingAssets/timelineReady fire earlier)
    // A 60 s safety timer closes it regardless.
    property bool proxySwitchBusy: false
    property string proxySwitchPhase: ""
    property string proxySwitchLabel: ""
    property var proxySwitchApply: null

    function beginProxySwitch(label, applyFn) {
        proxySwitchLabel = label
        proxySwitchApply = applyFn
        proxySwitchPhase = "applying"
        proxySwitchBusy = true
        proxySwitchPopup.open()
        proxySwitchSafety.restart()
        proxySwitchStart.restart()
        console.log("ProxySwitch: overlay opened -", label)
    }

    function finishProxySwitch(why) {
        if (!proxySwitchBusy) return
        proxySwitchStart.stop()
        proxySwitchSafety.stop()
        proxySwitchBusy = false
        proxySwitchPhase = ""
        proxySwitchApply = null
        proxySwitchPopup.close()
        console.log("ProxySwitch: overlay closed -", why)
    }

    Timer {
        id: proxySwitchStart
        interval: 80
        repeat: false
        onTriggered: {
            var scheduled = false
            try {
                console.log("ProxySwitch: applying (install/uninstall)")
                scheduled = root.proxySwitchApply ? root.proxySwitchApply() : false
                console.log("ProxySwitch: apply done, rebuild scheduled =", scheduled)
            } catch (e) {
                console.warn("ProxySwitch: apply failed:", e)
            }
            if (scheduled) root.proxySwitchPhase = "waitInstall"
            else root.finishProxySwitch("nothing changed")
        }
    }

    Timer {
        id: proxySwitchSafety
        interval: 60000
        repeat: false
        onTriggered: {
            console.warn("ProxySwitch: safety timeout after 60 s in phase", root.proxySwitchPhase, "- closing overlay")
            root.finishProxySwitch("safety timeout")
        }
    }

    Connections {
        target: Backend
        function onProxyInstallationChanged() {
            if (root.proxySwitchBusy && root.proxySwitchPhase === "waitInstall") {
                console.log("ProxySwitch: rebuild starting")
                root.proxySwitchPhase = "rebuilding"
            }
        }
        // Installing proxies resolves the media on a loader thread (see
        // BackendManager::refreshProxyInstallations()): live progress for the
        // project loading dialog, and the end of a pass that changed nothing
        // (e.g. every proxy failed to resolve) must not leave the switching
        // overlay waiting for a rebuild that will never come.
        function onProxyInstallProgress(done, total, fileName) {
            if (loadingDialog.visible && total > 0)
                loadingDialog.setStep("Preparing media " + done + "/" + total + (fileName ? " - " + fileName : ""))
        }
        function onProxyInstallPassFinished(rebuildScheduled) {
            if (!rebuildScheduled && root.proxySwitchBusy && root.proxySwitchPhase === "waitInstall")
                root.finishProxySwitch("nothing changed")
        }
    }

    Connections {
        target: editingWorkspaceLoader.item ? editingWorkspaceLoader.item.timelineEngine : null
        function onPreviewReady() {
            if (root.proxySwitchBusy && root.proxySwitchPhase === "rebuilding")
                root.finishProxySwitch("rebuilt timeline ready (previewReady)")
        }
    }

    Popup {
        id: proxySwitchPopup
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        padding: 24
        enter: Transition {}
        exit: Transition {}
        z: 10000

        Overlay.modal: Rectangle { color: "#99000000" }

        background: Rectangle {
            color: "#2b2f33"
            border.color: "#f0b030"
            border.width: 1
            radius: 6
        }

        contentItem: Row {
            spacing: 16
            // Loader: destroyed when closed, see LoadingDialog.qml
            Loader {
                active: proxySwitchPopup.visible
                width: 44
                height: 44
                anchors.verticalCenter: parent.verticalCenter
                sourceComponent: BusyIndicator {}
            }
            Text {
                text: root.proxySwitchLabel
                color: "#ffffff"
                font.pixelSize: 16
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }

    // --- BIZTONSÁGOS LEÁLLÍTÁSI LOGIKA ---

    function checkCleanupAndQuit() {
        if (root.isSafeToQuit) return  // Már elindult a kilépés

        if (loggingWorkspaceLoader.status === Loader.Null &&
            editingWorkspaceLoader.status === Loader.Null &&
            renderWorkspaceLoader.status === Loader.Null &&
            Backend.cacheManager.generatingProxyCount === 0) {

            console.log("All engines destroyed safely. Quitting now.")
            root.isSafeToQuit = true
            forceQuitTimeout.stop()
            Backend.forceQuit()
        } else {
            console.log("Waiting for engines to stop...")
        }
    }

    // Safety net: forceQuit() is a raw _exit(0) that bypasses every C++
    // destructor, so checkCleanupAndQuit() above deliberately WAITS for an
    // in-flight proxy generation to actually confirm it stopped (rather
    // than just assuming cancelAllProxyGeneration() worked) before quitting
    // - otherwise the app would always close instantly but leave a
    // truncated proxy file behind, which is the exact bug this is fixing.
    // That wait is normally sub-second, but ProxyGenerator.cpp documents a
    // known, rare case (a pathologically stalled source - a FIFO, a hung
    // network mount) where the worker's own pipeline teardown can block
    // indefinitely even after a successful cancel. Without this timer,
    // that one rare case would turn "app always closes instantly" into
    // "app can hang closed forever" - strictly worse than before this
    // whole shutdown-cancel mechanism existed.
    Timer {
        id: forceQuitTimeout
        interval: 20000
        repeat: false
        onTriggered: {
            if (!root.isSafeToQuit) {
                console.log("Shutdown taking too long (stalled proxy generation?) - forcing quit anyway")
                root.isSafeToQuit = true
                Backend.forceQuit()
            }
        }
    }

    // --- Autosave timers (plan_autosave.md) ---
    // Establishes the "what is on disk" baseline right after a load/new
    // project, from the LIVE state (the loaded JSON differs from the file in
    // tiny ways), as soon as the app is not busy.
    Timer {
        id: autosaveBaselineTimer
        interval: 2000
        repeat: true
        running: root.isProjectOpen && !root.autosaveBaselineValid
        onTriggered: {
            if (root.autosaveBusy()) return
            root.autosaveBaseline = root.projectStateKey(root.getCompleteProjectJSON())
            root.autosaveBaselineValid = true
        }
    }

    Timer {
        id: autosaveTimer
        interval: root.autosaveIntervalSec * 1000
        repeat: true
        running: root.isProjectOpen && root.autosaveEnabled
        onTriggered: root.autosaveTick()
    }

    // Re-evaluates checkCleanupAndQuit() when the in-flight proxy
    // generation(s) actually finish stopping - the three Loaders'
    // onStatusChanged handlers (further below) only cover their own
    // condition, not this one.
    Connections {
        target: Backend.cacheManager
        function onGeneratingProxyCountChanged() { checkCleanupAndQuit() }
    }

    onClosing: function(close) {
        if (root.isSafeToQuit) {
            close.accepted = true
            return
        }

        if (Backend.signalQuitRequested()) {
            // SIGINT/SIGTERM: never ask. Keep the work as a recovery copy.
            if (unsavedDialog.opened) unsavedDialog.close()
            if (root.autosaveEnabled && root.hasUnsavedChanges())
                root.writeRecoveryCopyNow()
        } else if (!root.quitConfirmed && root.hasUnsavedChanges()) {
            close.accepted = false
            root.guardUnsaved("quitting", function() { root.quitConfirmed = true; root.close() })
            return
        }

        console.log("Initiating safe shutdown sequence...")
        close.accepted = false
        root.visible = false

        // AI clients first: no tool call may reach the timeline while it is
        // torn down, and the shutdown ends in a raw _exit (forceQuit) that
        // would leave this window's MCP socket + discovery file behind.
        objectTask.closeProject()
        AiControl.shutdown()
        AiWorker.shutdown()
        Speech.shutdown()
        CleanVoice.shutdown()

        // Before tearing anything else down - see checkCleanupAndQuit()'s
        // generatingProxyCount wait, and this function's own comment on
        // why forceQuit() can't be trusted to clean this up itself.
        Backend.cacheManager.cancelAllProxyGeneration()
        forceQuitTimeout.start()

        Backend.projectBinModel.clear()

        unloadPage(loggingWorkspaceLoader)
        unloadPage(editingWorkspaceLoader)
        unloadPage(renderWorkspaceLoader)

        checkCleanupAndQuit()
    }

    // Quitting in the first seconds, while a page is still loading: Qt 6.4 crashes (QQuickMenu destructor)
    // when a Loader drops a half-made page, so that one is finished first.
    function unloadPage(loader) {
        if (loader.status === Loader.Loading) loader.asynchronous = false
        loader.active = false
    }

    // The clips of a timeline as the export takes them. timelineId "" /
    // undefined = the active one (live from the panel); any other comes from
    // its stored state.
    function getTimelineClipsForRender(timelineId) {
        if (!editingWorkspaceLoader.item) {
            console.log("EditingWorkspace not loaded")
            return []
        }

        var workspace = editingWorkspaceLoader.item
        if (!workspace.timelinePanel) {
            console.log("Timeline panel not found")
            return []
        }
        var tp = workspace.timelinePanel, store = workspace.timelineStore
        var stored = timelineId && timelineId !== store.activeId ? store.storedTracksOf(timelineId) : null
        if (timelineId && timelineId !== store.activeId && !stored) return []

        var clips = []
        var count = stored ? stored.clips.length : tp.clipsModel.count
        for (var i = 0; i < count; i++) {
            var clip = stored ? stored.clips[i] : tp.clipsModel.get(i)
            var tr = stored ? stored.tracks.get(clip.trackId) : null
            // Hidden video tracks / muted audio tracks are excluded from
            // the EXPORT too, not just from the preview - the same thing
            // Kdenlive and Premiere do. A linked A/V pair stays decoupled
            // here as well, because the video half and the audio half are
            // separate rows on separate tracks: hiding V1 drops only V1's
            // video rows, A1's audio rows still render.
            if (stored ? (tr && tr.silenced) : tp.isTrackSilenced(clip.trackId)) continue
            var gain = stored ? (tr ? tr.volume : 1.0) * stored.masterVolume : tp.trackVolumeOf(clip.trackId) * tp.masterVolume
            clips.push(store.engineClip(clip, {
                clipId: clip.clipId,
                trackId: clip.trackId,
                trackVolume: Math.min(10, gain),
                trackPan: stored ? (tr ? tr.pan : 0.0) : tp.trackPanOf(clip.trackId),
                itemName: clip.itemName,
                itemPath: clip.itemPath,
                startTime: clip.startTime,
                durationSeconds: clip.durationSeconds,
                xPos: clip.xPos,
                sourceOffset: clip.sourceOffset || 0,
                speed: clip.speed || 1,
                // RenderEngine::startRender() defaults both of these to
                // true when absent (RenderEngine.cpp ~line 83-84), which
                // made every row - including audio-only rows from a
                // linked A/V pair - render as BOTH video and audio. That
                // doubled audio under an audiomixer (mixing=TRUE) and,
                // near a one-sided-audio dissolve, rendered a mismatched
                // audio length vs. the live preview. These roles are
                // already correct in clipsModel (set per-row in
                // TimelineDropArea.qml) - just weren't being forwarded.
                hasVideo: clip.hasVideo || false,
                hasAudio: clip.hasAudio || false,
                hasTransition: clip.hasTransition || false,
                transitionDuration: clip.transitionDuration || 0,
                transitionType: clip.transitionType || "",
                transitionBorder: clip.transitionBorder || 0,
                transitionInvert: clip.transitionInvert || false,
                effects: store.engineEffects(clip),
                // Title clips have no itemPath at all, so without these
                // two the export path can't tell them apart from a
                // file-backed row with a missing file and drops them
                // silently - the title shows in the Project Monitor but
                // not in the rendered file. RenderEngine::startRender()
                // reads exactly these key names (RenderEngine.cpp's
                // clip.clipKind / clip.titleParams).
                clipKind: clip.clipKind || "",
                titleParams: clip.titleParams || "",
                nestedClips: clip.clipKind === "timeline" ? store.nestedClipsOf(clip.timelineRef, timelineId) : []
            }, stored ? stored.clips : null))
        }

        return clips
    }

    // proxy_build_plan.md Part J.2: every DISTINCT video source-file
    // itemId used by a clip currently on the timeline whose proxy at the
    // project's configured target resolution+format isn't ready (and
    // isn't already queued/generating - re-offering in-flight work would
    // be confusing, not helpful). Deliberately narrower than
    // Backend.projectBinModel.videoItemIds() (which the Proxy tab's bulk
    // button uses on purpose, Part D14): proxying footage that's in the
    // bin but never cut onto the timeline wastes GPU minutes and disk.
    // Returns {missingIds: [...], offlineCount: N} - offline (file
    // genuinely missing from disk, not just lacking a proxy) is reported
    // separately rather than silently folded into "missing", since
    // requestProxyGeneration() would just no-op on those anyway.
    // project/proxyEnabled may come back as a bool or as the string "true"/"false"
    // (older saves, QSettings round trips): "false" must not count as enabled
    function proxyEnabledSetting() {
        return String(Backend.getSetting("project/proxyEnabled", false)) === "true"
    }
    // Over ALL sets of the project's variant list: {missingIds (distinct items missing in
    // at least one set), fileCount (item x set pairs missing), sets: [{resolution, format,
    // count}] (only sets with something missing), offlineCount}.
    function missingTimelineProxyItemIds() {
        if (!root.proxyEnabledSetting()) return {missingIds: [], fileCount: 0, sets: [], offlineCount: 0}

        var variants = Backend.proxyVariants()
        var clips = getTimelineClipsForRender()
        // Only bin items of type "video" ever get a proxy (images, titles,
        // audio never do), but an image clip also reports hasVideo=true.
        var videoIds = {}
        var vids = Backend.projectBinModel.videoItemIds()
        for (var v = 0; v < vids.length; v++) videoIds[vids[v]] = true
        var seen = {}
        var itemIds = []
        var offlineCount = 0
        for (var i = 0; i < clips.length; i++) {
            var clip = clips[i]
            if (!clip.hasVideo || !clip.itemPath) continue
            var itemId = Backend.projectBinModel.itemIdForPath(clip.itemPath)
            if (!itemId || seen[itemId] || !videoIds[itemId]) continue
            seen[itemId] = true

            // Not registered with CacheManager, or source file gone from
            // disk: nothing can be generated - report as offline.
            if (!Backend.cacheManager.sourceAvailable(itemId)) {
                offlineCount++
                console.warn("missingTimelineProxyItemIds: item offline/unregistered:", itemId, clip.itemPath)
                continue
            }
            itemIds.push(itemId)
        }

        var missingIds = [], missingSeen = {}, sets = [], fileCount = 0
        for (var k = 0; k < variants.length; k++) {
            var count = 0
            for (var j = 0; j < itemIds.length; j++) {
                var status = Backend.cacheManager.getProxyStatus(itemIds[j], variants[k].resolution, variants[k].format)
                if (status === "ready" || status === "generating" || status === "pending") continue
                count++
                if (!missingSeen[itemIds[j]]) { missingSeen[itemIds[j]] = true; missingIds.push(itemIds[j]) }
            }
            if (count > 0) { sets.push({resolution: variants[k].resolution, format: variants[k].format, count: count}); fileCount += count }
        }
        return {missingIds: missingIds, fileCount: fileCount, sets: sets, offlineCount: offlineCount}
    }

    // Queues what is missing in a set (the bin's videos that have no ready/queued proxy
    // of it); returns how many were queued. Used by the Proxy tab and the open prompt.
    function generateMissingProxiesFor(resolution, format, device) {
        return Backend.cacheManager.generateMissingProxies(resolution, format, device)
    }

    // A confirmed delete from the Proxy tab (ProjectSettingsDialog.proxyVariantDeleteRequested):
    // if the set is the active proxy the preview first switches to the original (its files
    // must not be deleted while the timeline plays them), then the set leaves the list and
    // its queued/running jobs and cache files are removed.
    property var pendingProxyDelete: null
    // keepInList: only the cache files go (Cache tab "Empty"), the set stays in the project's list.
    function deleteProxySet(resolution, format, keepInList) {
        if (Backend.proxyActiveVariant() === resolution + "@" + format) {
            pendingProxyDelete = {resolution: resolution, format: format, keep: keepInList === true}
            Backend.setProxyActiveVariant("")
            root.beginProxySwitch("Switching to original media\u2026", function() {
                Backend.setProxyActiveVariant("")
                return Backend.refreshProxyInstallations()
            })
        } else {
            finishProxyDelete(resolution, format, keepInList === true)
        }
    }
    function finishProxyDelete(resolution, format, keepInList) {
        if (keepInList !== true) Backend.removeProxyVariantFromList(resolution, format)
        Backend.cacheManager.deleteProxyVariant(resolution, format)
        newProjectWindow.pxRefresh()
        Backend.logOperation("proxy_variant_delete", {resolution: resolution, format: format})
    }
    onProxySwitchBusyChanged: {
        if (!proxySwitchBusy && pendingProxyDelete) {
            var d = pendingProxyDelete
            pendingProxyDelete = null
            finishProxyDelete(d.resolution, d.format, d.keep === true)
        }
    }

    // proxy_build_plan.md Part J.2: called once the loading dialog closes
    // after a project open/Kdenlive import, if proxy editing is enabled
    // and the timeline has clips whose proxy isn't ready yet. Never
    // silent either way - the user is always asked, never auto-generated
    // and never left in an enabled-but-silently-incomplete state.
    function checkMissingTimelineProxies() {
        if (!root.isProjectOpen) return
        var result = missingTimelineProxyItemIds()
        if (result.missingIds.length === 0) return
        proxyBackfillPromptDialog.missingIds = result.missingIds
        proxyBackfillPromptDialog.offlineCount = result.offlineCount
        proxyBackfillPromptDialog.missingFiles = result.fileCount
        proxyBackfillPromptDialog.missingSets = result.sets
        proxyBackfillPromptDialog.open()
    }

    function getTimelineDurationForRender(timelineId) {
        if (!editingWorkspaceLoader.item) return 0
        var workspace = editingWorkspaceLoader.item
        if (!workspace.timelinePanel) return 0
        var store = workspace.timelineStore
        if (timelineId && timelineId !== store.activeId) {
            var st = store.storedTracksOf(timelineId), end = 0
            for (var i = 0; st && i < st.clips.length; i++) end = Math.max(end, st.clips[i].startTime + st.clips[i].durationSeconds)
            return end
        }
        // contentEndSeconds (the true end of the last clip), NOT
        // totalSeconds - totalSeconds now includes 60s of scroll/ruler
        // headroom past the last clip (see TimelinePanel.qml), which
        // would render as extra black tail if used here directly.
        return workspace.timelinePanel.contentEndSeconds || 0
    }

    // Same reach-through pattern as getTimelineClipsForRender()/
    // getTimelineDurationForRender() above, but as a PROPERTY, not a
    // function: the toolbar buttons' `enabled` must re-evaluate when the
    // Loader finishes and when the undo/redo stacks change, and a plain
    // function call is not a binding dependency.
    readonly property var timelinePanelRef:
        editingWorkspaceLoader.item ? editingWorkspaceLoader.item.timelinePanel : null
    // The preview's TimelineEngine (render settings read its canvas and
    // timeline mode).
    readonly property var timelineEngineRef:
        editingWorkspaceLoader.item ? editingWorkspaceLoader.item.timelineEngine : null

    // The clips' transcripts, for both Clip Monitors.
    readonly property alias transcripts: transcriptStore
    TranscriptStore { id: transcriptStore }

    // The objects of the recordings (Logging, Objects tab) and the work on them.
    readonly property alias objects: objectStore
    readonly property alias objectTask: objectTask
    ObjectStore {
        id: objectStore
        usersOf: function(id) {
            var seen = new Set()
            root.clipsWithObjects().forEach(function(u) { if (u.ids.indexOf(id) >= 0) seen.add((u.clip.clipKind === "title" ? "title " : "") + "\"" + u.clip.itemName + "\" on " + u.timeline) })
            return Array.from(seen)
        }
    }
    ObjectTask { id: objectTask; store: objectStore }
    MaskWarning { mask: objectTask }
    // Something about an object changed: the timelines that use it show it at once.
    Connections {
        target: objectStore
        function onRevisionChanged() { Qt.callLater(root.refreshObjects) }
    }
    function clipsWithObjects() {          // [{timeline, clip, ids}] of every timeline
        var out = [], store = timelineStoreRef
        if (!store || store.suppressCapture || !isProjectOpen) return out
        store.captureActive()
        store.items.forEach(function(it) {
            ;(it && it.state && it.state.clips || []).forEach(function(c) {
                var text = String(c.effects || "")
                if (text.indexOf('"object"') < 0) return
                var ids = []
                try {
                    JSON.parse(text).forEach(function(e) {
                        if (e.follow && e.follow.object) ids.push(e.follow.object)
                        ;(e.nodes || []).forEach(function(n) { if (n.params && n.params.objectMask && n.params.objectMask.object) ids.push(n.params.objectMask.object) })
                    })
                } catch (x) {}
                if (ids.length) out.push({ timeline: it.name, clip: c, ids: ids })
            })
        })
        return out
    }
    function refreshObjects() {
        if (!clipsWithObjects().length) return
        editingWorkspaceLoader.item.updateTimelineEngine()
        timelineStoreRef.revision++         // (a timeline shown in a Clip Monitor)
    }
    // Logging, Objects tab, this object on this picture ("" = none yet)
    function editObject(file, id, seconds) {
        var item = Backend.projectBinModel.itemIdForPath(file)
        if (!item) { editingWorkspaceLoader.item.timelinePanel.showTimelineNotice("This recording is not in the Project Bin: add it there first."); return }
        openInLogging(item, 2, seconds)
        if (id) loggingWorkspaceLoader.item.objectsPanel.chooseOf(file, id)
    }

    // The multi-timeline store (TimelineStore.qml).
    readonly property var timelineStoreRef:
        editingWorkspaceLoader.item ? editingWorkspaceLoader.item.timelineStore : null

    // Project Settings opened on its Timelines tab (the button next to the
    // timeline combo, Timeline > Manage Timelines...).
    function openTimelineSettings() {
        newProjectWindow.isNewProject = false
        newProjectWindow.initialTab = 1
        newProjectWindow.show()
    }

    // A switch from the combo / Manage window: a small notice in the middle
    // (not the project Loading dialog), shown first and painted, then the
    // switch; it closes when the engine reports the timeline ready, at once
    // for an empty timeline, and after 20 s at the latest.
    function switchTimeline(id) {
        var s = timelineStoreRef
        if (!s || id === s.activeId || !s.items.has(id)) return
        timelineSwitchNotice.name = s.items.get(id).name
        timelineSwitchNotice.visible = true
        timelineSwitchDefer.target = id
        timelineSwitchDefer.restart()
    }
    Timer {
        id: timelineSwitchDefer
        property string target: ""
        interval: 40          // let the notice paint before the (blocking) rebuild
        onTriggered: {
            var s = root.timelineStoreRef
            var r = s ? s.switchTo(target, null) : null
            var p = root.timelinePanelRef
            if (!r || !r.ok || !p || p.clipsModel.count === 0) timelineSwitchNotice.visible = false
        }
    }
    Connections {
        target: root.timelineEngineRef
        ignoreUnknownSignals: true
        function onTimelineReady() { timelineSwitchNotice.visible = false }
    }
    // Render always renders the active timeline: after a switch the Render
    // tab's resolution / frame-rate defaults follow its profile (codec,
    // format, bitrate stay the user's).
    Connections {
        target: root.timelineStoreRef
        ignoreUnknownSignals: true
        function onSwitched(id) {
            var rw = renderWorkspaceLoader.item
            if (rw && rw.settingsPanel && rw.settingsPanel.resetToProjectProfile) rw.settingsPanel.resetToProjectProfile()
        }
        function onActiveProfileChanged() { onSwitched("") }
    }

    // ---- Keyboard shortcuts (plan_shortcuts.md) -------------------------
    // Every application shortcut comes from ONE registry, Backend.shortcuts
    // (src/core/ShortcutManager.cpp): its key table is user-editable in
    // Settings -> Keyboard. It dispatches from an event filter on this
    // window, independent of which panel has keyboard focus, and only while
    // no text field is being edited and no popup/menu/dialog is open (no
    // registry key ever fires while typing - Ctrl+Z stays the field's own
    // undo). "editing"-scope actions additionally need the Editing/Effects
    // layout. Every match ends up in runAction() below.
    readonly property bool shortcutEditingScope: root.isProjectOpen && root.isTimelineWorkspace
                                                 && !!editingWorkspaceLoader.item
    Binding {
        target: Backend.shortcuts
        property: "editingScopeActive"
        value: root.shortcutEditingScope
    }
    Binding {
        target: Backend.shortcuts
        property: "loggingScopeActive"
        value: root.isProjectOpen && root.currentWorkspace === "Logging" && !!loggingWorkspaceLoader.item
    }
    // Colour tab: playback/navigation keys only (the timeline is not shown).
    Binding {
        target: Backend.shortcuts
        property: "navigationOnly"
        value: root.isColourWorkspace
    }
    // Where keyboard focus goes when text editing ends (Enter/Esc/click outside).
    Binding {
        target: Backend.shortcuts
        property: "focusRoot"
        value: root.isTimelineWorkspace ? editingWorkspaceLoader.item
             : (root.currentWorkspace === "Logging" && loggingWorkspaceLoader.item ? loggingWorkspaceLoader.item
                : root.contentItem)
    }
    Connections {
        target: Backend.shortcuts
        function onActivated(id) { root.runAction(id) }
    }

    // " (Ctrl+S)" for a tooltip/menu text, "" when the action is unbound.
    // Reads Backend.shortcuts.revision so callers' bindings follow rebinds.
    function shortcutHint(id) {
        var t = Backend.shortcuts.revision >= 0 ? Backend.shortcuts.displayText(id) : ""
        return t ? " (" + t + ")" : ""
    }
    function shortcutMenuText(label, id) {
        var t = Backend.shortcuts.revision >= 0 ? Backend.shortcuts.displayText(id) : ""
        return t ? label + "\t" + t : label
    }

    // Cut / Copy / Paste as the toolbar and the Edit menu show them (what
    // they act on: ClipClipboard.can).
    function canClipboard(verb) {
        var p = root.timelinePanelRef
        return root.isProjectOpen && root.shortcutEditingScope && !!p && p.clipboard.can(verb)
    }

    // The single entry point of every registry shortcut.
    function runAction(id) {
        switch (id) {
        case "undo":
            if (root.isProjectOpen && root.isTimelineWorkspace && root.timelinePanelRef) root.timelinePanelRef.undo()
            return
        case "redo":
            if (root.isProjectOpen && root.isTimelineWorkspace && root.timelinePanelRef) root.timelinePanelRef.redo()
            return
        case "save":
            saveProject()
            return
        case "save_as":
            if (root.isProjectOpen) saveAsWindow.show()
            return
        case "find_said":
            if (root.isProjectOpen && root.timelinePanelRef) transcriptSearchWindow.open()
            return
        case "new_project":
            root.guardUnsaved("creating a new project", function() {
                newProjectWindow.isNewProject = true
                newProjectWindow.show()
            })
            return
        case "quit":
            root.close()
            return
        case "open_settings":
            settingsWindow.show()
            return
        case "ai_pause":
            AiControl.togglePaused()
            return
        }

        if (root.currentWorkspace === "Logging") {
            if (loggingWorkspaceLoader.item) loggingWorkspaceLoader.item.runMark(id)
            return
        }
        // "editing" scope: the dispatcher only gets here while the
        // Editing/Effects layout is shown.
        var ws = editingWorkspaceLoader.item
        if (!ws || !ws.timelinePanel) return
        // "colour" scope: only dispatched in the Colour tab.
        if (id.indexOf("colour_") === 0) {
            if (ws.colourLayout) ws.colourLayout.nodeEditor.runShortcut(id)
            return
        }
        var tp = ws.timelinePanel
        var eng = ws.timelineEngine
        if (ws.transcriptMonitorShown) {        // the keys of the picture that is in view
            var tm = ws.sourceMonitor, one = { frame_back: -tm.frameMs, frame_fwd: tm.frameMs, second_back: -1000, second_fwd: 1000 }[id]
            if (one !== undefined) { tm.step(one); return }
            if (id === "play_pause") { tm.toggle(); return }
        }
        switch (id) {
        case "mark_in": ws.sourceMonitor.markIn(); break
        case "mark_out": ws.sourceMonitor.markOut(); break
        case "clear_in_out": ws.sourceMonitor.clearMarks(); break
        case "play_in_out": if (ws.sourceMonitor.visible) ws.sourceMonitor.parts.play(); break
        case "play_pause": ws.projectMonitor.togglePlayPause(); break
        case "frame_back": if (eng) eng.stepSeek(eng.position - ws.projectFrameMs()); break
        case "frame_fwd": if (eng) eng.stepSeek(eng.position + ws.projectFrameMs()); break
        case "second_back": if (eng) eng.seek(eng.position - 1000); break
        case "second_fwd": if (eng) eng.seek(eng.position + 1000); break
        case "go_start": if (eng) eng.seek(0); break
        case "go_end": if (eng && eng.totalDuration > 0) eng.seek(eng.totalDuration); break
        case "prev_cut": tp.seekToAdjacentCut(-1); break
        case "next_cut": tp.seekToAdjacentCut(1); break
        case "track_up": tp.moveActiveTrack(-1); break
        case "track_down": tp.moveActiveTrack(1); break
        case "select_at_playhead": tp.selectClipAtPlayhead(); break
        case "split": tp.splitAtPlayhead(); break
        case "trim_start": tp.trimStartToPlayhead(); break
        case "trim_end": tp.trimEndToPlayhead(); break
        case "delete_clip":
            // in the keyframe editor Delete removes the selected keyframes
            if (!tp.clipboard.colourMode && tp.clipboard.area === "keyframes" && tp.clipboard.selectedKeys().length) tp.clipboard.deleteKeys()
            else tp.deleteSelectedClip()
            break
        case "toggle_push": tp.setPushEnabled(!tp.pushEnabled); break
        case "cut":
        case "copy":
        case "paste":
        case "paste_attributes": tp.clipboard.run(id); break
        case "toggle_ripple": tp.rippleEditEnabled = !tp.rippleEditEnabled; break
        case "toggle_ripple_all_tracks": tp.rippleAllTracks = !tp.rippleAllTracks; break
        case "toggle_split_mode": tp.splitAllTracksMode = !tp.splitAllTracksMode; break
        case "zoom_in": tp.zoomIn(); break
        case "zoom_out": tp.zoomOut(); break
        case "zoom_fit": tp.zoomToFit(); break
        default: console.warn("runAction: unknown action", id)
        }
    }

    // The program ended unexpectedly the last time: said once this window is on
    // the screen (a window shown before it stays hidden).
    property bool lastStopTold: ProblemReport.lastStop === ""
    Connections {
        target: root
        enabled: !root.lastStopTold
        function onAfterAnimating() {
            root.lastStopTold = true
            Qt.callLater(root.reportProblem, true)
        }
    }
    function reportProblem(afterStop) {
        var path = currentProjectFilePath()
        reportDialog.projectFile = path !== "" && Backend.fileExists(path) ? path : ""
        reportDialog.present(afterStop)
    }

    // Ends in-place text editing (shared by the fields' Enter/Esc handlers).
    function releaseTextFocus() { Backend.shortcuts.releaseTextFocus() }

    // --- Autosave / crash recovery helpers (plan_autosave.md) ---
    function currentProjectFilePath() {
        var fileName = Backend.getSetting("project/fileName", "")
        var location = Backend.getSetting("project/location", "")
        if (fileName === "" || location === "") return ""
        if (!fileName.endsWith(".gpucs")) fileName += ".gpucs"
        return location + "/" + fileName
    }
    function autosavePathFor(projectPath) { return projectPath + ".autosave" }

    // Project file format version. Bump ONLY when renaming/removing/
    // reinterpreting existing fields (adding fields is safe: getSetting()
    // defaults apply). When bumping, the old->new conversion goes into a
    // SEPARATE converter program shipped alongside the app (so this file does
    // not grow with every legacy format); see the rule in TODO.txt.
    readonly property string projectFormatVersion: "1.0"

    function parseFormatVersion(v) {
        var m = /^\s*(\d+)(?:\.(\d+))?\s*$/.exec(String(v))
        if (!m) return null
        return [parseInt(m[1]), m[2] === undefined ? 0 : parseInt(m[2])]
    }
    function compareFormatVersion(a, b) {
        if (a[0] !== b[0]) return a[0] < b[0] ? -1 : 1
        if (a[1] !== b[1]) return a[1] < b[1] ? -1 : 1
        return 0
    }
    // Upgrades projectData in place to projectFormatVersion. Pure data
    // transform: must NOT touch application state, so a refused file
    // leaves the open project intact.
    function migrateProjectData(projectData) {
        if (!projectData || typeof projectData !== "object" || Array.isArray(projectData))
            return {ok: false, error: "Project file does not contain a project object"}
        var hadVersion = projectData.version !== undefined && projectData.version !== null
                         && String(projectData.version).trim() !== ""
        var from = hadVersion ? String(projectData.version) : "1.0"
        var cur = parseFormatVersion(from)
        if (!cur)
            return {ok: false, fromVersion: from, error: "Unrecognized project format version \"" + from + "\""}
        var target = parseFormatVersion(projectFormatVersion)
        if (compareFormatVersion(cur, target) > 0)
            return {ok: false, fromVersion: from, newer: true,
                    error: "This project was saved by a newer version of GPU Cine Studio (project format "
                           + from + "; this version supports up to " + projectFormatVersion + ")."}
        var v = cur[0] + "." + cur[1]
        while (compareFormatVersion(parseFormatVersion(v), target) < 0) {
            switch (v) {
            // case "1.0":
            //     // rename/convert fields in projectData here
            //     v = "1.1"
            //     break
            default:
                return {ok: false, fromVersion: from, error: "No migration path from project format " + v}
            }
        }
        var migrated = (from !== projectFormatVersion)
        projectData.version = projectFormatVersion
        if (migrated || !hadVersion)
            console.log("Project format: " + (hadVersion ? "migrated " + from + " -> " + projectFormatVersion
                                                          : "no version field, treated as legacy 1.0"))
        return {ok: true, fromVersion: from}
    }

    readonly property var renderQualityFamilies: ["nvenc", "vaapi", "x26x", "vp9"]
    function renderQualityForSave() {
        var out = {}
        for (var i = 0; i < renderQualityFamilies.length; i++) {
            var v = String(Backend.getSetting("project/renderQuality/" + renderQualityFamilies[i], ""))
            if (v !== "") out[renderQualityFamilies[i]] = v
        }
        return out
    }

    // Comparison key: the project JSON with the fields that change on every
    // call (lastSaved, currentWorkspace) removed, so an untouched project
    // does not look "changed" just because time passed.
    function projectStateKey(jsonText) {
        try {
            var o = JSON.parse(jsonText)
            if (o.projectSettings) {
                delete o.projectSettings.lastSaved
                delete o.projectSettings.currentWorkspace
            }
            if (o.timelines && o.timelines.items) {
                // Derived from the clips (content end + scroll headroom), not
                // a user edit: it changes transiently while a freshly created
                // project's timeline initializes, which otherwise produced a
                // false autosave (plan_autosave.md test 9). The clips
                // themselves are still compared, so real edits are never
                // missed. (Now per-timeline, inside each item's `state`.)
                for (var ti = 0; ti < o.timelines.items.length; ti++) {
                    var it = o.timelines.items[ti]
                    if (it && it.state) delete it.state.totalSeconds
                }
            }
            return JSON.stringify(o)
        } catch (e) { return "" }
    }

    function autosaveBusy() {
        if (!isProjectOpen) return true
        if (loadingDialog.visible) return true
        if (!editingWorkspaceLoader.item) return true   // otherwise the timeline would autosave empty
        var eng = editingWorkspaceLoader.item.timelineEngine
        if (eng && (eng.playing || eng.reloadingAssets)) return true
        if (timelinePanelRef && timelinePanelRef.undoDepth > 0) return true   // open edit operation
        if (proxySwitchBusy) return true
        return false
    }

    function autosaveTick() {
        if (!autosaveBaselineValid || autosaveBusy()) return
        var path = currentProjectFilePath()
        if (path === "") return
        var json = getCompleteProjectJSON()
        var key = projectStateKey(json)
        if (key === "") return
        if (key === autosaveBaseline) {
            // Back to the saved state (e.g. via undo): nothing to keep.
            if (autosaveLastWritten !== "") {
                Backend.removeFile(autosavePathFor(path))
                autosaveLastWritten = ""
                autosaveStatusText = ""
            }
            return
        }
        if (key === autosaveLastWritten) return   // already written this exact state
        if (Backend.saveProjectToFile(autosavePathFor(path), json)) {
            autosaveLastWritten = key
            if (timelineStoreRef) timelineStoreRef.saveHistories("autosave")
            autosaveStatusText = "Autosaved " + Qt.formatTime(new Date(), "HH:mm:ss")
            console.log("Autosave written:", autosavePathFor(path))
        } else {
            autosaveStatusText = "Autosave FAILED"
            console.error("Autosave failed:", autosavePathFor(path))
        }
    }

    // Last-chance recovery write used on signal-initiated quit; unlike
    // autosaveTick() it ignores the busy checks (playing etc.).
    function writeRecoveryCopyNow() {
        if (!editingWorkspaceLoader.item) return
        var path = currentProjectFilePath()
        if (path === "") return
        var recPath = autosavePathFor(path)
        if (Backend.saveProjectToFile(recPath, getCompleteProjectJSON())) {
            if (timelineStoreRef) timelineStoreRef.saveHistories("autosave")
            console.log("Signal quit: recovery copy written:", recPath)
        } else
            console.error("Signal quit: recovery copy FAILED:", recPath)
    }

    // True if there are unsaved changes relative to the on-disk project.
    // Independent of whether autosave is enabled.
    function hasUnsavedChanges() {
        if (!isProjectOpen) return false
        if (!autosaveBaselineValid) return false
        if (!editingWorkspaceLoader.item) return false
        var key = projectStateKey(getCompleteProjectJSON())
        return key !== "" && key !== autosaveBaseline
    }

    function guardUnsaved(actionText, actionFn) {
        if (!hasUnsavedChanges()) { actionFn(); return }
        unsavedDialog.actionText = actionText
        unsavedDialog.errorText = ""
        unsavedDialog.pendingAction = actionFn
        unsavedDialog.open()
    }

    // Track counts of a new project created before the Editing page was loaded.
    property var pendingNewTimeline: null

    // A new project starts with ONE empty timeline ("Timeline 1") with the
    // track counts picked in the dialog's Timelines tab and the profile / fit
    // commitSettings() wrote to project/*.
    function initNewProjectTimeline(counts) {
        root.pendingNewTimeline = null
        var ws = editingWorkspaceLoader.item
        ws.resetTimeline()
        var st = ws.timelineStore
        var state = st.withTrackCounts(st.emptyState(), counts.v, counts.a)
        st.initSingle(state, null)
        ws.loadProjectJSON(JSON.stringify(state), null)
        st.suppressCapture = false
    }

    // the subtitle tracks are on the timeline of Editing and Effects
    function showSubtitleRows() { if (currentWorkspace !== "Editing" && currentWorkspace !== "Effects") currentWorkspace = "Editing" }
    FileDialog {
        id: subtitleFileDialog
        title: "Load Subtitles"
        nameFilters: ["Subtitles (*.srt *.vtt)", "All files (*)"]
        onAccepted: { root.showSubtitleRows(); root.timelinePanelRef.subtitles.load(decodeURIComponent(selectedFile.toString().replace(/^file:\/\//, ""))) }
    }
    function showTranscriptJobs() {
        currentWorkspace = "Render"
        Qt.callLater(function() { if (renderWorkspaceLoader.item) renderWorkspaceLoader.item.showQueue(2) })
    }
    // A file of the bin in the Logging workspace, paused; tab: 0 Clip Information,
    // 1 Transcript, 2 Objects, -1 as it is; seconds: where, -1 = where it is / its start.
    function openInLogging(itemId, tab, seconds) {
        if (!loggingWorkspaceLoader.item || !itemId) return
        currentWorkspace = "Logging"
        loggingWorkspaceLoader.item.openItem(itemId, tab < 0 ? loggingWorkspaceLoader.item.infoTab : tab, seconds)
    }
    // A row of the Project Bin in the other workspace's bin (Editing <-> Logging): that
    // workspace comes up, the row is selected there and its file is in the monitor, paused.
    function showInOtherBin(itemId) {
        var logging = loggingWorkspaceLoader.item, editing = editingWorkspaceLoader.item
        if (!logging || !editing || !itemId) return
        if (currentWorkspace === "Logging") editing.showBinItem(itemId)
        else { currentWorkspace = "Logging"; logging.showBinItem(itemId) }
    }
    function openObjects(dir, list) {
        objectTask.closeProject()
        objectStore.openProject(dir, list)
        Stabiliser.openProject(dir)
    }
    function showAiModels(task) { settingsWindow.showAiModelsPage(task || "") }
    ProjectCommands {
        id: projectCommands
        app: root
        projectDialog: newProjectWindow
        importDialog: timelineImportDialog
        exportDialog: timelineExportDialog
        workspace: editingWorkspaceLoader.item
        logging: loggingWorkspaceLoader.item
    }
    ObjectCommands { id: objectCommands; task: objectTask; workspace: editingWorkspaceLoader.item }
    StudioCommands { id: studioCommands; objects: objectCommands; project: projectCommands; render: renderWorkspaceLoader.item; settings: settingsWindow; autoTask: editingWorkspaceLoader.item ? editingWorkspaceLoader.item.colourLayout.autoTask : null; trackTask: editingWorkspaceLoader.item ? editingWorkspaceLoader.item.colourLayout.trackTask : null; projectJson: function() { return root.getCompleteProjectJSON() } }
    function studioCommand(json) { return JSON.stringify(studioCommands.run(JSON.parse(json))) }

    // The undo histories go with the project file just written.
    function historiesSaved() {
        if (timelineStoreRef) timelineStoreRef.saveHistories("saved")
        Backend.cacheManager.clearHistoryFiles("autosave")
        Stills.projectSaved()
        Luts.projectSaved()
    }

    function saveProject() {
        if (!isProjectOpen) return false

        var fullPath = currentProjectFilePath()
        if (fullPath === "") {
            console.log("Error: Project file name or location not set.")
            return false
        }

        var completeJSON = root.getCompleteProjectJSON()

        // Keep a .bak of the previous version (non-fatal if it fails).
        if (!Backend.backupProjectFile(fullPath))
            console.warn("Could not write .bak backup for:", fullPath)

        if (Backend.saveProjectToFile(fullPath, completeJSON)) {
            console.log("Project saved successfully to:", fullPath)
            Backend.addToRecentProjects(fullPath, Backend.getSetting("project/name", "Untitled"))
            root.autosaveBaseline = projectStateKey(completeJSON)
            root.autosaveBaselineValid = true
            root.autosaveLastWritten = ""
            root.autosaveStatusText = ""
            Backend.removeFile(autosavePathFor(fullPath))   // manual save makes the recovery copy redundant
            historiesSaved()
            return true
        } else {
            console.log("Error: Failed to save project to:", fullPath)
            return false
        }
    }

    // Save As = "this same editing session, stored somewhere new". The
    // ORIGINAL .gpucs and its .cache/ are never touched: no move, no
    // delete, no write. Deliberately does NOT call resetTimeline() or
    // clear the project bin (unlike the New Project flow below) - the open
    // session's content is exactly what is being saved - and deliberately
    // does NOT clear the undo/redo stacks: the clip set is identical
    // before and after, so every snapshot is still a valid state of this
    // same document (clearUndoHistory() exists for project SWITCHES).
    //
    // Returns "" on success, or an error message for the dialog.
    function saveProjectAs(parentDir, projectName, fileName) {
        if (!isProjectOpen) return "No project is open."

        // Remember the OLD project path before the settings below are
        // rewritten, so its stale recovery copy can be removed on success.
        var oldFullPath = currentProjectFilePath()

        // --- 1. all fallible filesystem work FIRST, before any state
        // mutation (same rule as the New Project OK handler) ---
        if (Backend.projectFolderWouldConflict(parentDir, projectName)) {
            return "\"" + Backend.resolveProjectFolderPath(parentDir, projectName)
                 + "\" already exists. Choose a different project name or location."
        }
        var newDir = Backend.createProjectFolder(parentDir, projectName)
        if (newDir === "") {
            return "Could not create the project folder in \"" + parentDir
                 + "\". Check that the location exists and is writable."
        }

        var oldDir = Backend.getSetting("project/location", "")
        var newFileName = fileName.endsWith(".gpucs") ? fileName : (fileName + ".gpucs")
        var newFullPath = newDir + "/" + newFileName

        // --- 2. warm cache for the copy. Non-fatal on failure: the cache
        // is derived data and validateAllItems() re-queues what's missing.
        // saveRegistry() first so the on-disk registry matches memory
        // (it is otherwise only written every 25% of generation progress).
        if (oldDir !== "" && oldDir !== newDir) {
            Backend.cacheManager.saveRegistry()
            if (!Backend.copyProjectCache(oldDir, newDir)) {
                console.warn("Save As: cache copy incomplete - affected waveforms "
                           + "will be regenerated on demand")
            }
        }

        if (!Stills.copyTo(newDir))
            console.warn("Save As: not every still of the Gallery could be copied")
        if (!Luts.copyTo(newDir))
            console.warn("Save As: not every LUT of the Gallery could be copied")
        if (!Speech.copyTo(newDir))
            console.warn("Save As: not every transcript could be copied")
        if (!ObjectMask.copyTo(newDir))
            console.warn("Save As: not every object mask could be copied")

        // --- 3. rebind the session identity. Only these three keys:
        // description/profile/tracks/thumbnails/decoder are NOT a storage
        // concern and must survive untouched. ---
        Backend.setSetting("project/fileName", newFileName)
        Backend.setSetting("project/location", newDir)
        Backend.setSetting("project/name", projectName)
        if (editingWorkspaceLoader.item && editingWorkspaceLoader.item.timelineEngine)
            editingWorkspaceLoader.item.timelineEngine.setProjectDir(newDir)

        // --- 4. point the cache manager at the new folder. isNewProject
        // false: the copied registry SHOULD be loaded and validated (that
        // validation is also what re-queues anything the copy missed, and
        // demotes any item that was mid-generation back to pending). ---
        Backend.initializeCacheForProject(newFullPath, false)

        // --- 5. rebase the ABSOLUTE waveform paths held per clip.
        // CacheManager::getWaveformPath() returns cacheDir + "/" + relPath
        // and EditingWorkspace.getProjectJSON() serializes it verbatim, so
        // without this the new .gpucs would carry absolute references into
        // the OLD project's .cache - a cross-project dependency that
        // breaks as soon as the old project is deleted. ---
        if (root.timelinePanelRef) {
            root.timelinePanelRef.rebaseWaveformPaths(oldDir + "/.cache",
                                                      newDir + "/.cache")
        }

        // --- 6. write it out. saveProject() also handles the ".gpucs"
        // suffix and adds the Recent Projects entry - the OLD entry is
        // left in place on purpose: both files exist and both are
        // openable, so both belong in the MRU list. ---
        var completeJSON = root.getCompleteProjectJSON()
        if (!Backend.saveProjectToFile(newFullPath, completeJSON)) {
            // The session is already rebound at this point, pointing at a
            // valid (if empty) folder - a plain Ctrl+S will retry.
            return "Could not write \"" + newFullPath
                 + "\". Check free disk space and permissions, then use Save."
        }
        Backend.addToRecentProjects(newFullPath, projectName)

        root.projectIdentityRevision++
        Backend.logOperation("project_save_as", {
            from: oldDir, to: newDir, fileName: newFileName, name: projectName
        })
        console.log("Project saved as:", newFullPath)

        root.autosaveBaseline = projectStateKey(completeJSON)
        root.autosaveBaselineValid = true
        root.autosaveLastWritten = ""
        root.autosaveStatusText = ""
        Backend.removeFile(autosavePathFor(newFullPath))
        historiesSaved()
        if (oldFullPath !== "") Backend.removeFile(autosavePathFor(oldFullPath))
        return ""
    }

    function getCompleteProjectJSON() {
        var projectData = {
            version: root.projectFormatVersion,
            projectSettings: {
                fileName: Backend.getSetting("project/fileName", ""),
                location: Backend.getSetting("project/location", ""),
                name: Backend.getSetting("project/name", "Untitled Project"),
                description: Backend.getSetting("project/description", ""),
                profile: {
                    width: Backend.getSetting("project/width", "auto"),
                    height: Backend.getSetting("project/height", "auto"),
                    fps: Backend.getSetting("project/fps", "auto")
                },
                videoTracks: Backend.getSetting("project/videoTracks", 2),
                audioTracks: Backend.getSetting("project/audioTracks", 2),
                thumbnails: {
                    video: Backend.getSetting("project/videoThumbnails", true),
                    audio: Backend.getSetting("project/audioThumbnails", true)
                },
                decoder: Backend.getSetting("project/decoder", "nvdec_h264"),
                proxy: {
                    enabled: root.proxyEnabledSetting(),
                    targetResolution: Backend.getSetting("project/proxyTargetResolution", "960x540"),
                    activeResolution: Backend.getSetting("project/proxyActiveResolution", "Original (no proxy)"),
                    format: Backend.getSetting("project/proxyFormat", "h264_intra"),
                    // (the three above stay for older readers; the LIST of proxy sets is not
                    // here: it lives in .cache/cache_registry.json, saved at once)
                    activeVariant: Backend.proxyActiveVariant(),
                    pauseDuringPlayback: Backend.getSetting("project/proxyPauseDuringPlayback", false),
                    generationPaused: String(Backend.getSetting("project/proxyGenerationPaused", false)) === "true",
                    computeDevice: Backend.getSetting("project/proxyComputeDevice", "")
                },
                clipFitting: {
                    scaling: Backend.getSetting("project/fitScaling", "fit"),
                    anchorH: Backend.getSetting("project/fitAnchorH", "center"),
                    anchorV: Backend.getSetting("project/fitAnchorV", "center")
                },
                // Render "Quality / speed" choice per encoder family (only
                // explicit choices; a missing entry = that family's default).
                renderQuality: renderQualityForSave(),
                lastSaved: new Date().toISOString(),
                currentWorkspace: currentWorkspace
            },
            projectBin: {},
            timelines: {},
            audio: {},
            effects: {}
        }

        if (loggingWorkspaceLoader.item) {
            try {
                var loggingJSON = loggingWorkspaceLoader.item.getProjectJSON()
                projectData.projectBin = JSON.parse(loggingJSON)
            } catch(e) {
                console.error("Failed to get LoggingWorkspace data:", e)
            }
        }

        if (editingWorkspaceLoader.item) {
            try {
                projectData.timelines = editingWorkspaceLoader.item.timelineStore.getTimelinesJSONObject()
            } catch(e) {
                console.error("Failed to get EditingWorkspace data:", e)
            }
        }

        // the Colour workspace's stills (pictures in <project>/stills)
        var gallery = Stills.toJson()
        if (gallery.stills) projectData.gallery = gallery
        // (the recordings' objects are in a file of their own, <project>/masks/objects.json)
        // its LUTs (files in <project>/luts)
        var luts = Luts.toJson()
        if (luts.luts) projectData.luts = luts

        return JSON.stringify(projectData, null, 2)
    }

    ProjectSettingsDialog {
        transientParent: root
        id: newProjectWindow
        timelineStore: root.timelineStoreRef

        transformCountFn: function() {
            return root.timelinePanelRef ? root.timelinePanelRef.countTransformClips() : 0
        }

        onProxySwitchRequested: function(label) {
            root.beginProxySwitch(label, function() { return Backend.refreshProxyInstallations() })
        }

        onProxyVariantDeleteRequested: function(resolution, format) {
            root.deleteProxySet(resolution, format)
        }
        onProxyVariantEmptyRequested: function(resolution, format) {
            root.deleteProxySet(resolution, format, true)
        }

        onAccepted: {
            // plan_home_end_canvasframe.md: apply the canvas-frame view
            // preference on every path (new project and open-project settings).
            if (editingWorkspaceLoader.item && editingWorkspaceLoader.item.refreshCanvasFrameSetting)
                editingWorkspaceLoader.item.refreshCanvasFrameSetting()

            // Guarded: this dialog is ALSO reused for File > Project
            // Settings... on an already-open project (isNewProject set to
            // false there). Unguarded, Save on an open project would wipe
            // the Project Bin and reset the timeline on every settings
            // tweak - this body is the "create a brand new project" flow,
            // not "I changed a setting".
            if (!newProjectWindow.isNewProject) {
                // Timelines tab: new / duplicated / renamed / deleted
                // timelines, notes and per-timeline settings go to the store
                // first. When the live timeline was deleted the store
                // switches to the new active one - that switch loads it with
                // its own profile, so the rebuild below is not needed.
                var tplan = newProjectWindow.timelinesPlan
                newProjectWindow.timelinesPlan = null
                var tres = (tplan && root.isProjectOpen && root.timelineStoreRef)
                           ? root.timelineStoreRef.applyDialogPlan(tplan) : null
                if (tres && tres.switched) {
                    newProjectWindow.rescaleRequest = null
                    return
                }
                // The video track's restriction caps (canvas size / fps) are
                // only applied inside TimelineEngine::setClips(), and an
                // unchanged clip list is skipped there - so a profile change
                // on an open project would not reach the preview until the
                // next load. reloadAssets() is the existing "force a full
                // rebuild" path (the proxy feature uses it the same way).
                if (newProjectWindow.profileChanged && root.isProjectOpen
                        && editingWorkspaceLoader.item && editingWorkspaceLoader.item.timelineEngine) {
                    console.log("Project profile changed - rebuilding timeline with the new canvas")
                    var rr = newProjectWindow.rescaleRequest
                    var rescaled = 0
                    if (rr && root.timelinePanelRef)
                        rescaled = root.timelinePanelRef.rescaleClipTransforms(rr.oldW, rr.oldH, rr.newW, rr.newH)
                    newProjectWindow.rescaleRequest = null
                    if (rescaled > 0) {
                        // The changed effects make setClips() take its full
                        // rebuild, which also applies the new canvas caps:
                        // one rebuild for both.
                        editingWorkspaceLoader.item.updateTimelineEngine()
                    } else {
                        editingWorkspaceLoader.item.timelineEngine.reloadAssets()
                    }
                }
                return
            }

            console.log("Creating new project with selected settings...")
            root.autosaveBaselineValid = false
            root.autosaveLastWritten = ""
            root.autosaveStatusText = ""
            Backend.projectBinModel.clear()
            Backend.mediaAvailability.reset()

            var nrow = newProjectWindow.tlModel.count > 0 ? newProjectWindow.tlModel.get(0) : null
            var ncounts = { v: nrow ? nrow.vTracks : 2, a: nrow ? nrow.aTracks : 2 }
            // Still loading in the background right after the start: its
            // onLoaded makes the timeline then. Without one, nothing edited
            // in this project would ever be saved.
            root.pendingProjectOpen = null
            if (editingWorkspaceLoader.item) root.initNewProjectTimeline(ncounts)
            else root.pendingNewTimeline = ncounts

            root.isProjectOpen = true
            root.currentWorkspace = "Logging"

            var fn = Backend.getSetting("project/fileName", "")
            var loc = Backend.getSetting("project/location", "")
            var pn = Backend.getSetting("project/name", "Untitled")

            if (editingWorkspaceLoader.item && editingWorkspaceLoader.item.timelineEngine)
                editingWorkspaceLoader.item.timelineEngine.setProjectDir(loc)
            Stills.open(loc)
            Luts.open(loc)
            transcriptStore.open(loc)
            openObjects(loc)

            if (fn !== "" && loc !== "") {
                var fullPath = loc + "/" + fn
                if (!fullPath.endsWith(".gpucs")) fullPath += ".gpucs"
                Backend.addToRecentProjects(fullPath, pn)

                // Initialize cache for the new project - isNewProject:true
                // so a leftover cache_registry.json from a DIFFERENT,
                // unrelated project that happened to be saved in this same
                // folder isn't inherited (see CacheManager::initialize()).
                Backend.initializeCacheForProject(fullPath, true)
                console.log("Cache initialized for new project at:", loc)

                // Write the .gpucs out immediately. A project's folder
                // now exists from the moment it is CREATED, not from the
                // first Ctrl+S, so the folder should never be a mystery
                // empty directory in the user's Videos folder - it is a
                // real, openable (if empty) project from the start. This
                // also means Save/Open/Recent all work before the user
                // has ever pressed Save.
                root.saveProject()
            }
        }
    }

    FileDialog {
        id: openProjectDialog
        title: "Open Project"
        nameFilters: ["GPU Cine Studio Projects (*.gpucs)"]
        fileMode: FileDialog.OpenFile
        onAccepted: {
            var filePath = selectedFile.toString().replace("file://", "")
            loadProject(filePath)
        }
    }

    About { id: aboutWindow; transientParent: root }
    GPUInfoDialog { id: gpuInfoDialog; transientParent: root }
    UpdateDialog { id: updateDialog; transientParent: root }
    ReportDialog { id: reportDialog; transientParent: root; }
    TimelineExportDialog { id: timelineExportDialog; transientParent: root; store: root.timelineStoreRef }
    TimelineImportDialog {
        id: timelineImportDialog
        transientParent: root
        // the timelines are in the project: show them, look for their media
        function done(r) {
            if (!r.ok) { showError(r.message); return }
            root.currentWorkspace = "Editing"
            root.startMediaCheck(root.liveTimelineClips())
            close()
            if (r.notes && r.notes.length > 0) root.showMediaStatus(r.notes.join(" "))
        }
        onAccepted: function(list, fileName) { done(root.timelineStoreRef.importTimelines(list, fileName, loadingDialog)) }
        onAcceptedFile: function(fileJson, keys) { done(root.timelineStoreRef.importTimelineFile(fileJson, keys, loadingDialog)) }
    }
    // ---- timelines of other projects (TimelineStore.links) ----
    property alias linkDialog: linkTimelineDialog
    LinkTimelineDialog {
        id: linkTimelineDialog
        transientParent: root
        store: root.timelineStoreRef
        onDone: function(id) {
            Backend.projectBinModel.setTimelineClips(root.timelineStoreRef.virtualClipData())
            root.startMediaCheck(root.liveTimelineClips())
        }
    }
    function loadLinkedTimelines(ids) {
        root.timelineStoreRef.loadLinks(ids)
        root.startMediaCheck(root.liveTimelineClips())
    }
    Dialog {
        id: linkedChangedDialog
        objectName: "linkedChangedDialog"
        title: "Linked project changed"
        modal: true
        anchors.centerIn: parent
        closePolicy: Popup.CloseOnEscape
        property var list: []           // [{id, name, projectName}]
        function present(changed) {
            var ids = changed.map(function(x) { return x.id })
            list = (visible ? list.filter(function(x) { return ids.indexOf(x.id) < 0 }) : []).concat(changed)
            open()
        }
        ColumnLayout {
            spacing: 12
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#eff0f1"
                text: linkedChangedDialog.list.map(function(x) { return "\"" + x.name + "\" was changed in the project \"" + x.projectName + "\"." }).join("\n")
            }
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#a0a4a8"
                font.pixelSize: 12
                text: "If its length is different now, what is behind it moves by the Push setting. Later: right-click it in the Timelines tab of the Project Bin."
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                Button { objectName: "linkedLater"; text: "Later"; onClicked: linkedChangedDialog.close() }
                Button {
                    objectName: "linkedLoadNow"
                    text: "Load Now"
                    onClicked: {
                        linkedChangedDialog.close()
                        root.loadLinkedTimelines(linkedChangedDialog.list.map(function(x) { return x.id }))
                    }
                }
            }
        }
    }
    Connections {
        target: root.timelineStoreRef
        ignoreUnknownSignals: true
        function onLinkedProjectsChanged(list) { linkedChangedDialog.present(list) }
        function onLinkProblem(text) { root.showMediaStatus(text) }
    }
    Connections {       // network drives tell nothing about their files
        target: Qt.application
        function onStateChanged() { if (Qt.application.state === Qt.ApplicationActive) Backend.linkedProjects.check() }
    }
    TranscriptSearchWindow {
        id: transcriptSearchWindow
        transientParent: root
        panel: root.timelinePanelRef
        workspace: editingWorkspaceLoader.item
        store: root.transcripts
    }
    HistoryWindow {
        id: historyWindow
        transientParent: root
        panel: root.timelinePanelRef
        editable: root.isProjectOpen && root.isTimelineWorkspace
        timelineName: {
            var s = root.timelineStoreRef
            return (s && s.revision >= 0 && s.items.has(s.activeId)) ? s.items.get(s.activeId).name : ""
        }
    }
    Rectangle {
        id: timelineSwitchNotice
        objectName: "timelineSwitchNotice"
        property string name: ""
        visible: false
        parent: Overlay.overlay
        anchors.centerIn: parent
        z: 1000
        width: switchNoticeRow.implicitWidth + 40
        height: 48
        radius: 8
        color: "#e6202326"
        border.color: "#4a9eff"
        onVisibleChanged: if (visible) switchNoticeSafety.restart(); else switchNoticeSafety.stop()
        Timer { id: switchNoticeSafety; interval: 20000; onTriggered: timelineSwitchNotice.visible = false }
        Row {
            id: switchNoticeRow
            anchors.centerIn: parent
            spacing: 10
            Loader {   // destroyed when hidden, see LoadingDialog.qml
                active: timelineSwitchNotice.visible
                width: 24; height: 24
                anchors.verticalCenter: parent.verticalCenter
                sourceComponent: BusyIndicator {}
            }
            Text {
                objectName: "timelineSwitchNoticeText"
                anchors.verticalCenter: parent.verticalCenter
                text: "Switching to " + timelineSwitchNotice.name + "\u2026"
                color: "white"
                font.pixelSize: 14
            }
        }
    }

    LoadingDialog {
        transientParent: root
        id: loadingDialog
        // Fires the open-time proxy-backfill check (proxy_build_plan.md
        // Part J.2) once this modal window actually closes - Qt.callLater
        // so it finishes tearing down first; opening another modal Dialog
        // on top of a still-closing ApplicationModal Window can land it
        // behind the dying window on X11 (open()'s own raise()/
        // requestActivate() calls above exist for the same class of
        // problem). Only after TimelineEngine.timelineReady has actually
        // fired (loadProjectJSON()/finish() are what close this window)
        // is the timeline's clip list guaranteed populated to query.
        onVisibleChanged: {
            if (!visible && root.pendingProxyBackfillCheck) {
                root.pendingProxyBackfillCheck = false
                Qt.callLater(root.afterLoadMediaCheck)
            }
        }
    }
    MissingMediaDialog {
        id: missingMediaDialog
        transientParent: root
        workspace: editingWorkspaceLoader.item
        onStatusMessage: function(text) { root.showMediaStatus(text) }
        // The proxy-backfill prompt comes after this dialog, never together.
        onClosedAfterLoad: Qt.callLater(root.checkMissingTimelineProxies)
    }
    SettingsDialog {
        transientParent: root
        id: settingsWindow
        onReportProblem: { close(); root.reportProblem(false) }
        onAutosaveSettingsChanged: {
            var av = Backend.getSetting("autosave/enabled", true)
            root.autosaveEnabled = (av === true || String(av) === "true")
            var ai = parseInt(Backend.getSetting("autosave/intervalSec", 60))
            if (isNaN(ai)) ai = 60
            root.autosaveIntervalSec = Math.max(10, Math.min(3600, ai))
        }
    }

    // --- Crash recovery prompt (plan_autosave.md 5.3) ---
    Dialog {
        id: recoveryDialog
        title: "Unsaved changes found"
        modal: true
        anchors.centerIn: parent
        // Esc = the Cancel button; a click outside still does nothing
        closePolicy: Popup.CloseOnEscape

        property string projectPath: ""
        property string autosavePath: ""

        ColumnLayout {
            spacing: 12
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#eff0f1"
                text: "A recovery copy of this project exists. It was written after the last save, so the application was probably closed without saving or crashed."
            }
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#a0a4a8"
                font.pixelSize: 12
                text: "Recovery copy: " + Backend.fileModifiedText(recoveryDialog.autosavePath)
            }
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#a0a4a8"
                font.pixelSize: 12
                text: "Project file: " + Backend.fileModifiedText(recoveryDialog.projectPath)
            }
        }
        footer: RowLayout {
            spacing: 10
            Item { Layout.fillWidth: true }
            Button {
                text: "Restore"
                onClicked: {
                    var p = recoveryDialog.projectPath
                    var a = recoveryDialog.autosavePath
                    recoveryDialog.close()
                    root.loadProjectFrom(p, a)
                }
            }
            Button {
                text: "Open last saved"
                onClicked: {
                    var p = recoveryDialog.projectPath
                    recoveryDialog.close()
                    root.loadProjectFrom(p, p)
                }
            }
            Button {
                text: "Cancel"
                onClicked: recoveryDialog.close()
            }
        }
    }

    // --- The project file is not the one the kept undo history was saved with ---
    Dialog {
        id: historyRefusedDialog
        title: "Undo history not loaded"
        modal: true
        anchors.centerIn: parent
        closePolicy: Popup.CloseOnEscape
        onClosed: Qt.callLater(root.afterLoadMediaCheck)

        property var names: []

        ColumnLayout {
            spacing: 12
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#eff0f1"
                text: "The project file was changed outside this copy of the program since its undo history was saved, so the old steps no longer fit and were not loaded."
            }
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#eff0f1"
                text: (historyRefusedDialog.names.length === 1 ? "Timeline: " : "Timelines: ") + historyRefusedDialog.names.join(", ")
            }
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#a0a4a8"
                font.pixelSize: 12
                text: "The project itself opened normally. The next save replaces the old history."
            }
        }
        footer: Item {
            implicitHeight: historyRefusedOk.implicitHeight + 24
            Shortcut {
                sequences: ["Return", "Enter"]
                enabled: historyRefusedDialog.visible
                onActivated: historyRefusedDialog.close()
            }
            Button {
                id: historyRefusedOk
                objectName: "historyRefusedOk"
                anchors.right: parent.right
                anchors.rightMargin: 12
                y: 4
                text: "OK"
                onClicked: historyRefusedDialog.close()
            }
        }
    }

    // --- Unsaved-changes prompt (quit / project switch) (plan_autosave.md 5a) ---
    Dialog {
        id: unsavedDialog
        title: "Unsaved changes"
        modal: true
        anchors.centerIn: parent
        // Esc = the Cancel button; a click outside still does nothing
        closePolicy: Popup.CloseOnEscape
        onRejected: doAction("cancel")

        property var pendingAction: null
        property string actionText: ""
        property string errorText: ""

        ColumnLayout {
            spacing: 12
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#eff0f1"
                text: "The project \"" + Backend.getSetting("project/name", "Untitled") + "\" has changes that were not saved. Save them before " + unsavedDialog.actionText + "?"
            }
            Label {
                visible: text !== ""
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#f0b030"
                text: unsavedDialog.errorText
            }
        }
        footer: Item {
            implicitHeight: unsavedButtons.implicitHeight + 24
            RowLayout {
                id: unsavedButtons
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                anchors.topMargin: 4
                anchors.bottomMargin: 20
                spacing: 10
                // Enter = Save. Inside the dialog: a Shortcut outside a modal popup does not fire.
                // Esc = Cancel is the dialog's own closePolicy.
                Shortcut {
                    sequences: ["Return", "Enter"]
                    enabled: unsavedDialog.visible
                    onActivated: unsavedDialog.doAction("save")
                }
                Item { Layout.fillWidth: true }
                Button { objectName: "unsavedSave"; text: "Save"; onClicked: unsavedDialog.doAction("save") }
                Button { text: "Don't save"; onClicked: unsavedDialog.doAction("discard") }
                Button { objectName: "unsavedCancel"; text: "Cancel"; onClicked: unsavedDialog.doAction("cancel") }
            }
        }

        function doAction(kind) {
            if (kind === "cancel") {
                pendingAction = null
                actionText = ""
                errorText = ""
                close()
                return
            }
            var act = pendingAction
            if (kind === "save") {
                if (!root.saveProject()) {
                    errorText = (actionText === "quitting")
                        ? "Saving failed – the application was not closed."
                        : ("Saving failed – " + actionText + " was not performed.")
                    return
                }
            } else if (kind === "discard") {
                Backend.removeFile(autosavePathFor(root.currentProjectFilePath()))
            }
            pendingAction = null
            errorText = ""
            close()
            if (act) act()
        }
    }

    SaveAsDialog {
        transientParent: root
        id: saveAsWindow
        onAccepted: function(parentDir, projectName, fileName) {
            var err = root.saveProjectAs(parentDir, projectName, fileName)
            if (err !== "") {
                saveAsWindow.showError(err)   // stay open so the user can correct
                return
            }
            saveAsWindow.close()
        }
    }

    ImportKdenliveDialog {
        transientParent: root
        id: importKdenliveWindow
        onAccepted: function(kdenlivePath, parentDir, projectName, fileName, options) {
            var err = root.commitKdenliveImport(kdenlivePath, parentDir, projectName, fileName, options)
            if (err !== "") {
                importKdenliveWindow.showError(err)
                return
            }
            importKdenliveWindow.close()
        }
    }

    // Mirrors the New Project flow (ProjectSettingsDialog.qml's
    // onAccepted at this file's own newProjectWindow handler) and
    // loadProject() below: all fallible filesystem work happens BEFORE
    // any state mutation, so a failure (name conflict, bad folder)
    // leaves the current session untouched and the dialog open to retry.
    function commitKdenliveImport(kdenlivePath, parentDir, projectName, fileName, options) {
        root.autosaveBaselineValid = false
        root.autosaveLastWritten = ""
        root.autosaveStatusText = ""
        var convert = Backend.convertKdenliveProject(kdenlivePath, options || {})
        if (!convert.ok) return convert.error || "Could not read this Kdenlive project."

        if (Backend.projectFolderWouldConflict(parentDir, projectName)) {
            return "\"" + Backend.resolveProjectFolderPath(parentDir, projectName)
                 + "\" already exists. Choose a different project name or location."
        }
        var newDir = Backend.createProjectFolder(parentDir, projectName)
        if (newDir === "") {
            return "Could not create the project folder in \"" + parentDir
                 + "\". Check that the location exists and is writable."
        }

        // --- from here on, commit - no further failure path aborts ---
        Backend.projectBinModel.clear()
        Backend.mediaAvailability.reset()
        if (editingWorkspaceLoader.item) editingWorkspaceLoader.item.resetTimeline()

        var fn = fileName.endsWith(".gpucs") ? fileName : (fileName + ".gpucs")
        Backend.setSetting("project/fileName", fn)
        Backend.setSetting("project/location", newDir)
        Backend.setSetting("project/name", projectName)
        Backend.setSetting("project/description", convert.projectSettings.description)
        Backend.setSetting("project/width", convert.projectSettings.width)
        Backend.setSetting("project/height", convert.projectSettings.height)
        Backend.setSetting("project/fps", convert.projectSettings.fps)
        // Make the imported size/rate show up as a (custom) profile if no
        // existing profile matches it exactly.
        Backend.profileStore.ensureImportedProfile(convert.projectSettings.width,
                                                   convert.projectSettings.height,
                                                   String(convert.projectSettings.fps))
        Backend.setSetting("project/videoTracks", convert.projectSettings.videoTracks)
        Backend.setSetting("project/audioTracks", convert.projectSettings.audioTracks)
        Backend.setSetting("project/videoThumbnails", true)
        Backend.setSetting("project/audioThumbnails", true)
        Backend.setSetting("project/decoder", Backend.preferredDecoder || "nvdec_h264")
        Backend.setSetting("project/kdenliveImportSource", kdenlivePath)
        // Same global-default seeding a brand-new (non-import) project gets
        // via ProjectSettingsDialog.loadSettings() - Kdenlive import skips
        // that dialog entirely, so it has to be done here instead.
        // Newly added clips are cropped to fill the frame by default (existing
        // clips keep the importer's own transforms).
        Backend.setSetting("project/fitScaling", "fill")
        for (var rqi = 0; rqi < renderQualityFamilies.length; rqi++)
            Backend.setSetting("project/renderQuality/" + renderQualityFamilies[rqi], "")
        Backend.setSetting("project/fitAnchorH", "center")
        Backend.setSetting("project/fitAnchorV", "center")
        Backend.setSetting("project/proxyEnabled", Backend.getSetting("proxy/defaultEnabled", false))
        Backend.setSetting("project/proxyTargetResolution", Backend.getSetting("proxy/defaultTargetResolution", "960x540"))
        Backend.setSetting("project/proxyFormat", Backend.getSetting("proxy/defaultFormat", "h264_intra"))
        Backend.seedProxyVariantsForNewProject()
        Backend.setSetting("project/proxyPauseDuringPlayback", Backend.getSetting("proxy/defaultPauseDuringPlayback", false))
        Backend.cacheManager.setProxyPauseDuringPlayback(String(Backend.getSetting("project/proxyPauseDuringPlayback", false)) === "true")
        Backend.setSetting("project/proxyGenerationPaused", false)
        Backend.cacheManager.setProxyQueuePaused(false)
        Backend.setSetting("project/proxyComputeDevice", Backend.getSetting("proxy/defaultComputeDevice", ""))

        root.isProjectOpen = true
        if (editingWorkspaceLoader.item && editingWorkspaceLoader.item.timelineEngine)
            editingWorkspaceLoader.item.timelineEngine.setProjectDir(newDir)
        Stills.open(newDir)
        Luts.open(newDir)
        transcriptStore.open(newDir)
        openObjects(newDir)

        var fullPath = newDir + "/" + fn
        // isNewProject:true - a leftover cache_registry.json from a
        // different project in a reused folder must not be inherited.
        Backend.initializeCacheForProject(fullPath, true)
        root.pendingProxyBackfillCheck = true

        loadingDialog.reset()
        loadingDialog.open()
        loadingDialog.setWorkspace("Project Bin")
        Backend.projectBinModel.loadFromJson(convert.projectBinJson)
        root.awaitingMissingAtLoad = false
        var kdenliveState = JSON.parse(convert.editingJson)
        root.startMediaCheck(kdenliveState.clips || [])
        loadingDialog.setWorkspace("Editing Workspace")
        // The importer produces ONE timeline state: it becomes "Timeline 1"
        // of the new project (the store is seeded with a single entry).
        editingWorkspaceLoader.item.timelineStore.initSingle(kdenliveState, null)
        // loadProjectJSON() closes loadingDialog itself once the engine
        // signals timelineReady - same as the normal Open Project path.
        editingWorkspaceLoader.item.loadProjectJSON(convert.editingJson, loadingDialog)
        editingWorkspaceLoader.item.timelineStore.suppressCapture = false

        Backend.writeKdenliveImportReport(newDir, convert.report)
        Backend.setSetting("project/kdenliveImportReport", newDir + "/.import/kdenlive-import-report.json")

        root.saveProject()
        root.currentWorkspace = "Editing"
        Backend.logOperation("project_import_kdenlive", {
            source: kdenlivePath, dir: newDir,
            clips: convert.counts.clips, unsupported: convert.unsupported.length
        })
        return ""
    }

    function loadProject(filePath) {
        var autosavePath = autosavePathFor(filePath)
        if (!Backend.fileExists(autosavePath)) { loadProjectFrom(filePath, filePath); return }

        // Is the recovery copy valid JSON with the expected shape?
        var text = Backend.loadProjectFromFile(autosavePath)
        var valid = false
        try { var o = JSON.parse(text); valid = !!(o && o.projectSettings && o.timelines) } catch (e) {}
        if (!valid) {
            console.warn("Autosave file is not valid JSON, ignoring:", autosavePath)
            loadProjectFrom(filePath, filePath)
            return   // do NOT delete the bad file; the next manual save removes it
        }
        // If it matches the project file, there is nothing to ask.
        if (projectStateKey(text) === projectStateKey(Backend.loadProjectFromFile(filePath))) {
            Backend.removeFile(autosavePath)
            loadProjectFrom(filePath, filePath)
            return
        }
        recoveryDialog.projectPath = filePath
        recoveryDialog.autosavePath = autosavePath
        recoveryDialog.open()
    }

    // A project opened while the Editing workspace is still being created
    // (its Loader is asynchronous - a few seconds after start on a real GPU)
    // waits for it: without the workspace the timelines would be skipped
    // silently (empty timeline, empty timeline combo, bin loaded).
    property var pendingProjectOpen: null
    function loadProjectFrom(filePath, contentPath) {
        if (editingWorkspaceLoader.status === Loader.Loading || (!editingWorkspaceLoader.item
                && editingWorkspaceLoader.status !== Loader.Error)) {
            console.log("Project open waits for the Editing workspace to finish loading")
            pendingNewTimeline = null
            pendingProjectOpen = { filePath: filePath, contentPath: contentPath }
            return
        }
        // Version check BEFORE any state change: a refused file must leave
        // the currently open project untouched.
        var jsonContent = Backend.loadProjectFromFile(contentPath)
        var projectData = null
        if (jsonContent) {
            try { projectData = JSON.parse(jsonContent) } catch (e) { projectData = null }
        }
        if (projectData) {
            var mig = migrateProjectData(projectData)
            if (!mig.ok) {
                console.warn("Project open refused:", mig.error)
                Backend.logOperation("project_open_refused", {path: filePath, contentPath: contentPath,
                                                             version: String(mig.fromVersion || ""), error: mig.error})
                projectVersionDialog.detailText = mig.error
                projectVersionDialog.open()
                return
            }
        }

        root.autosaveBaselineValid = false
        root.autosaveLastWritten = ""
        root.autosaveStatusText = ""

        loadingDialog.reset()
        loadingDialog.open()
        loadingDialog.setStep("Reading project file...")

        if (!jsonContent) {
            loadingDialog.addLog("Error: Failed to load project from: " + filePath)
            loadingDialog.close()
            return
        }

        try {
            if (!projectData) throw new Error("Project file is not valid JSON")
            loadingDialog.setStep("Parsing project data...")

            loadingDialog.setWorkspace("Project Settings")
            if (projectData.projectSettings) {
                var settings = projectData.projectSettings
                Backend.setSetting("project/fileName", settings.fileName || "")
                loadingDialog.setStep("Setting project name: " + (settings.name || "Untitled Project"))
                // Trust where the file ACTUALLY is over what was
                // serialized into it - the user may have moved or renamed
                // the project folder since the last save, and
                // initializeCacheForProject() below derives the cache dir
                // from this same real path.
                var actualDir = filePath.substring(0, filePath.lastIndexOf("/"))
                var resolvedProjectDir = actualDir || (settings.location || "")
                Backend.setSetting("project/location", resolvedProjectDir)
                Stills.open(resolvedProjectDir, projectData.gallery || {})
                Luts.open(resolvedProjectDir, projectData.luts || {})
                transcriptStore.open(resolvedProjectDir)
                openObjects(resolvedProjectDir, projectData.objects)
                if (editingWorkspaceLoader.item && editingWorkspaceLoader.item.timelineEngine)
                    editingWorkspaceLoader.item.timelineEngine.setProjectDir(resolvedProjectDir)

                // Must run BEFORE loadFromJson() below, not after - the
                // Project Bin registers each item with CacheManager as it
                // loads (ProjectBinModel::revalidateTree()), and this is
                // what points CacheManager at THIS project's cache dir/
                // registry in the first place. Doing it after (as this
                // code used to) meant every registration from the open
                // path landed in - and was then immediately discarded by -
                // whatever project was open PREVIOUS to this one: its
                // loadRegistry() call clears m_items, and in the window
                // before that call its saveRegistry() calls wrote the new
                // project's items into the OLD project's cache_registry.json.
                // The Kdenlive import path already got this ordering right.
                Backend.initializeCacheForProject(filePath)
                root.pendingProxyBackfillCheck = true
                Backend.setSetting("project/name", settings.name || "Untitled Project")
                Backend.setSetting("project/description", settings.description || "")

                if (settings.profile) {
                    loadingDialog.setStep("Setting profile: " + (settings.profile.width || "auto") + "x" + (settings.profile.height || "auto") + " @ " + (settings.profile.fps || "auto") + " fps")
                    Backend.setSetting("project/width", settings.profile.width || "auto")
                    Backend.setSetting("project/height", settings.profile.height || "auto")
                    Backend.setSetting("project/fps", settings.profile.fps || "auto")
                }

                Backend.setSetting("project/videoTracks", settings.videoTracks || 2)
                Backend.setSetting("project/audioTracks", settings.audioTracks || 2)

                if (settings.thumbnails) {
                    Backend.setSetting("project/videoThumbnails", settings.thumbnails.video !== undefined ? settings.thumbnails.video : true)
                    Backend.setSetting("project/audioThumbnails", settings.thumbnails.audio !== undefined ? settings.thumbnails.audio : true)
                }

                Backend.setSetting("project/decoder", settings.decoder || "nvdec_h264")

                // Older .gpucs files saved before Phase 2 of the proxy
                // feature have no "proxy" key at all - fall back to the
                // same global defaults a brand-new project would get.
                // Projects saved before "Clip fitting" existed have no
                // clipFitting key: fit + centre = the old behaviour.
                var fitSettings = settings.clipFitting || {}
                Backend.setSetting("project/fitScaling", fitSettings.scaling || "fit")
                Backend.setSetting("project/fitAnchorH", fitSettings.anchorH || "center")
                Backend.setSetting("project/fitAnchorV", fitSettings.anchorV || "center")

                // Render quality/speed choices; older files have no
                // renderQuality key -> every family keeps its default.
                var rq = settings.renderQuality || {}
                for (var qi = 0; qi < renderQualityFamilies.length; qi++) {
                    var qf = renderQualityFamilies[qi]
                    Backend.setSetting("project/renderQuality/" + qf,
                        typeof rq[qf] === "string" ? rq[qf] : "")
                }

                var proxySettings = settings.proxy || {}
                Backend.setSetting("project/proxyEnabled",
                    String(proxySettings.enabled !== undefined ? proxySettings.enabled
                                                               : Backend.getSetting("proxy/defaultEnabled", false)) === "true")
                Backend.setSetting("project/proxyTargetResolution",
                    proxySettings.targetResolution || Backend.getSetting("proxy/defaultTargetResolution", "960x540"))
                Backend.setSetting("project/proxyFormat",
                    proxySettings.format || Backend.getSetting("proxy/defaultFormat", "h264_intra"))
                // The active proxy set; the list came with the cache registry, loaded above.
                var restoreArg = {
                    activeResolution: proxySettings.activeResolution || "Original (no proxy)",
                    format: proxySettings.format || Backend.getSetting("proxy/defaultFormat", "h264_intra"),
                    targetResolution: proxySettings.targetResolution || Backend.getSetting("proxy/defaultTargetResolution", "960x540")
                }
                if (proxySettings.activeVariant !== undefined) restoreArg.activeVariant = proxySettings.activeVariant
                Backend.restoreProxyVariants(restoreArg)
                Backend.setSetting("project/proxyPauseDuringPlayback",
                    proxySettings.pauseDuringPlayback !== undefined ? proxySettings.pauseDuringPlayback : Backend.getSetting("proxy/defaultPauseDuringPlayback", false))
                Backend.setSetting("project/proxyComputeDevice",
                    proxySettings.computeDevice !== undefined ? proxySettings.computeDevice : Backend.getSetting("proxy/defaultComputeDevice", ""))
                Backend.setSetting("project/proxyGenerationPaused", String(proxySettings.generationPaused) === "true")
                Backend.cacheManager.setProxyQueuePaused(String(proxySettings.generationPaused) === "true")
                Backend.cacheManager.setProxyPauseDuringPlayback(String(Backend.getSetting("project/proxyPauseDuringPlayback", false)) === "true")
            }

            loadingDialog.setWorkspace("Project Bin")
            if (projectData.projectBin && projectData.projectBin.sourceFiles) {
                var sourceFiles = projectData.projectBin.sourceFiles
                for (var i = 0; i < sourceFiles.length; i++) {
                    var file = sourceFiles[i]
                    loadingDialog.setStep("Loading file: " + (file.name || file.path || "Unknown"))
                }
                var projectBinJson = JSON.stringify(sourceFiles)
                Backend.projectBinModel.loadFromJson(projectBinJson)
                loadingDialog.setStep("Loaded " + sourceFiles.length + " files")
            } else {
                loadingDialog.setStep("No source files to load")
            }
            root.awaitingMissingAtLoad = false
            // Media check must see EVERY timeline's clips, not just the
            // active one - a clip that only exists on an inactive timeline is
            // still part of this project and still needs its media present.
            var allClips = []
            if (projectData.timelines && projectData.timelines.items) {
                for (var tli = 0; tli < projectData.timelines.items.length; tli++) {
                    var tlState = projectData.timelines.items[tli].state
                    if (tlState && tlState.clips) allClips = allClips.concat(tlState.clips)
                }
            }
            root.startMediaCheck(allClips)

            // Install this project's proxies now - it needs BOTH this
            // project's own proxy settings (restored above; the pass
            // inside initializeCacheForProject() ran against the PREVIOUS
            // project's/session's values) AND the loaded Project Bin
            // (refreshProxyInstallations() builds its desired set from the
            // bin's video items, so before loadFromJson() it sees nothing
            // on a fresh start). It must also precede loadProjectJSON()
            // below so the timeline is built straight from the proxies
            // instead of from the originals plus a second rebuild. Runs
            // even when the project has no source files, so proxies left
            // installed by a previously open project get uninstalled.
            // The install itself is asynchronous (assets are resolved on the
            // loader thread, this returns at once): the engine parks the clip
            // list below until the pass has finished, and the loading dialog
            // shows "Preparing media n/N" meanwhile.
            Backend.refreshProxyInstallations()

            loadingDialog.setWorkspace("Editing Workspace")
            if (editingWorkspaceLoader.item) {
                // Fill the timeline store from the project's `timelines`
                // object, then load the ACTIVE timeline's `state` through the
                // existing single-timeline loadProjectJSON() path (unchanged).
                editingWorkspaceLoader.item.timelineStore.initFromProject(projectData.timelines)
                var activeItem = editingWorkspaceLoader.item.timelineStore.activeItem()
                // The live profile + fit are the ACTIVE timeline's (the saved
                // projectSettings carry the same values; the timeline's own
                // settings win).
                if (activeItem) editingWorkspaceLoader.item.timelineStore.applySettingsToProject(activeItem.settings)
                if (activeItem && activeItem.state) {
                    var activeJson = JSON.stringify(activeItem.state)
                    var activeClipCount = activeItem.state.clips ? activeItem.state.clips.length : 0
                    loadingDialog.setStep("Loading " + activeClipCount + " clips to timeline...")
                    editingWorkspaceLoader.item.loadProjectJSON(activeJson, loadingDialog)
                    // Restore the active timeline's view (playhead, zoom,
                    // scroll, track height) after loadProjectJSON() rebuilt
                    // the model. loadProjectJSON() already applied the state's
                    // pixelsPerSecond; the store re-applies the saved view.
                    // suppressCapture stays true until the view is restored.
                    editingWorkspaceLoader.item.timelineStore.applyView(activeItem.view)
                    editingWorkspaceLoader.item.timelineStore.suppressCapture = false
                } else {
                    editingWorkspaceLoader.item.timelineStore.suppressCapture = false
                    loadingDialog.setStep("No editing data to load")
                    loadingDialog.finish()
                }
            } else {
                loadingDialog.setStep("No editing data to load")
                loadingDialog.finish()
            }

            if (editingWorkspaceLoader.item)
                root.historyRefused = editingWorkspaceLoader.item.timelineStore.loadHistories(contentPath !== filePath ? "autosave" : "saved")

            var projName = Backend.getSetting("project/name", filePath.split('/').pop())
            Backend.addToRecentProjects(filePath, projName)

            root.isProjectOpen = true
            root.currentWorkspace = "Editing"

            console.log("Project loaded successfully from:", filePath)

            if (contentPath !== filePath) {
                // Restored state: the on-disk .gpucs is OLDER than this, so
                // this counts as "not saved" until the next manual save.
                root.autosaveBaseline = "<restored>"
                root.autosaveBaselineValid = true
                root.autosaveLastWritten = projectStateKey(jsonContent)
                root.autosaveStatusText = "Restored from autosave – not saved yet"
            }
        } catch(e) {
            console.error("Failed to parse project JSON:", e)
            loadingDialog.addLog("Error: " + e.toString())
            loadingDialog.close()
            root.pendingProxyBackfillCheck = false
        }
    }

    // Shown at startup when an essential codec feature (H.264/H.265 or AAC
    // playback, MP4 render) is missing - typically the AppImage on a host
    // without gst-libav. "Don't show again" remembers the exact set of
    // missing features (Codecs.missingSignature), so it reappears if
    // something else goes missing later. Never shown when everything is OK.
    function maybeShowCodecDialog() {
        if (!Codecs.essentialMissing) return
        if (String(Backend.getSetting("warnings/codecsDismissed", "")) === Codecs.missingSignature) return
        codecMissingDialog.open()
    }

    Dialog {
        id: codecMissingDialog
        objectName: "codecMissingDialog"
        title: "Codecs Missing"
        modal: true
        anchors.centerIn: parent
        width: Math.min(620, root.width - 40)
        ColumnLayout {
            width: parent.width
            spacing: 12
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font.pixelSize: 13
                text: Codecs.pluginMode === "native"
                      ? "Some codecs are not available in the GStreamer installation this build uses. These features won't work:"
                      : "This package does not contain the patent-encumbered H.264/H.265/AAC software codecs - it uses the ones your distribution provides, and some are not installed. These features won't work:"
            }
            CodecStatusList {
                Layout.fillWidth: true
                onlyProblems: true
            }
            CheckBox {
                id: codecDontShowCheck
                objectName: "codecDontShowCheck"
                text: "Don't show this again"
            }
        }
        footer: DialogButtonBox {
            Button {
                text: "Close"
                objectName: "codecMissingClose"
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
        }
        // Esc (rejected) does the same as the Close button (accepted)
        onAccepted: rememberChoice()
        onRejected: rememberChoice()
        function rememberChoice() {
            if (codecDontShowCheck.checked)
                Backend.setSetting("warnings/codecsDismissed", Codecs.missingSignature)
        }
    }

    Dialog {
        id: noGPUDialog
        title: "No GPU Acceleration Available"
        modal: true
        anchors.centerIn: parent
        ColumnLayout {
            spacing: 15
            Label {
                text: "⚠️ Only software (CPU) decoding is available.\nVideo playback performance may be limited."
                font.pixelSize: 13
                Layout.preferredWidth: 400
                wrapMode: Text.WordWrap
            }
            Label {
                text: Codecs.softwareVideoDecoders.length > 0
                      ? "Available software decoders:\n" + Codecs.softwareVideoDecoders.map(function(n) { return "\u2713 " + n }).join("\n")
                      : "No software H.264/H.265 decoder is installed either - see GPU Cine Studio > Settings > Codecs."
                font.pixelSize: 12
                color: "#888888"
                Layout.preferredWidth: 400
            }
            Label {
                text: "Recommended: Install GPU drivers for better performance."
                font.pixelSize: 11
                font.italic: true
                Layout.preferredWidth: 400
                wrapMode: Text.WordWrap
            }
            CheckBox {
                id: dontShowAgainCheckbox
                text: "Don't show this again"
            }
        }
        standardButtons: Dialog.Ok
        onAccepted: {
            if (dontShowAgainCheckbox.checked) {
                Backend.setSetting("warnings/noGPU", false)
            }
        }
    }

    Dialog {
        id: projectVersionDialog
        objectName: "projectVersionDialog"
        title: "Cannot Open Project"
        modal: true
        anchors.centerIn: parent
        property string detailText: ""
        ColumnLayout {
            spacing: 15
            Label {
                text: projectVersionDialog.detailText
                wrapMode: Text.WordWrap
                Layout.preferredWidth: 420
            }
            Label {
                text: "The project was not opened and the file was left untouched. Please update GPU Cine Studio to open it."
                color: "#888888"
                wrapMode: Text.WordWrap
                Layout.preferredWidth: 420
            }
        }
        standardButtons: Dialog.Ok
    }

    Dialog {
        id: decoderUnavailableDialog
        title: "Preferred Decoder Missing"
        modal: true
        anchors.centerIn: parent
        ColumnLayout {
            spacing: 15
            Label {
                text: "The previously selected decoder (“" + root.missingDecoderName + "”) is not available on this system anymore."
                wrapMode: Text.WordWrap
                Layout.preferredWidth: 420
            }
            Label {
                text: "The application automatically switched to the best available decoder."
                color: "#888888"
                wrapMode: Text.WordWrap
                Layout.preferredWidth: 420
            }
        }
        standardButtons: Dialog.Ok
    }

    // proxy_build_plan.md Part J.2: shown once, right after a project
    // open/Kdenlive import finishes, when proxy editing is enabled and
    // the timeline has clips whose proxy isn't ready at the configured
    // target resolution/format. Deliberately two named-verb buttons, not
    // Yes/No - "No" to "generate them now, or later?" reads ambiguous.
    Dialog {
        id: proxyBackfillPromptDialog
        title: "Generate Missing Proxies?"
        modal: true
        anchors.centerIn: parent
        closePolicy: Popup.CloseOnEscape

        property var missingIds: []
        property int offlineCount: 0
        property int missingFiles: 0
        property var missingSets: []

        ColumnLayout {
            spacing: 15
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                text: proxyBackfillPromptDialog.missingFiles + " proxy file(s) are missing in "
                      + proxyBackfillPromptDialog.missingSets.length + " proxy set(s) for "
                      + proxyBackfillPromptDialog.missingIds.length
                      + " source file(s) used on the timeline, and generating them may take a while."
            }
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#888888"
                text: proxyBackfillPromptDialog.missingSets.map(function(x) {
                          return x.resolution + " \u00b7 " + x.format + " (" + x.count + ")" }).join(", ")
                      + (proxyBackfillPromptDialog.offlineCount > 0
                         ? " (" + proxyBackfillPromptDialog.offlineCount + " file(s) are missing from disk and were skipped)"
                         : "")
            }
            Label {
                Layout.preferredWidth: 440
                wrapMode: Text.WordWrap
                color: "#888888"
                text: "Later queues them with proxy generation paused (untick \u201cPause proxy generation\u201d in "
                      + "Project Settings \u203a Proxy to start). Disable Proxy Editing turns proxies off for this project."
            }
        }

        footer: DialogButtonBox {
            Button { objectName: "proxyPromptNow"; text: "Generate Now"; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { objectName: "proxyPromptLater"; text: "Later"; DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button {
                objectName: "proxyPromptDisable"
                text: "Disable Proxy Editing"
                DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole
                onClicked: proxyBackfillPromptDialog.disableProxyEditing()
            }
        }

        // Shared by Generate Now and Later: queue what is missing in every set. The
        // active proxy is NOT changed (generating and viewing are independent: only the
        // Project monitor's Active proxy combo switches what the preview plays).
        function queueMissing(paused) {
            var dev = Backend.getSetting("project/proxyComputeDevice", "")
            // pause first: nothing may start between queueing and pausing
            Backend.setSetting("project/proxyGenerationPaused", paused)
            Backend.cacheManager.setProxyQueuePaused(paused)
            var n = 0
            for (var i = 0; i < missingSets.length; i++)
                n += root.generateMissingProxiesFor(missingSets[i].resolution, missingSets[i].format, dev)
            root.saveProject()
            return n
        }
        function disableProxyEditing() {
            // Turned off BEFORE the save: the switch itself runs ~80 ms later
            Backend.setSetting("project/proxyEnabled", false)
            root.beginProxySwitch("Switching to original media\u2026", function() {
                return Backend.refreshProxyInstallations()
            })
            root.saveProject()
            Backend.logOperation("proxy_backfill_prompt", {choice: "disable", count: missingIds.length})
            close()
        }

        onAccepted: {
            var n = queueMissing(false)
            Backend.logOperation("proxy_backfill_prompt", {choice: "now", count: n, sets: missingSets.length})
        }
        // Later: proxy editing stays on, the missing ones are queued but paused
        onRejected: {
            var n = queueMissing(true)
            Backend.logOperation("proxy_backfill_prompt", {choice: "later_paused", count: n})
        }
    }

    Connections {
        target: Backend
        function onNoGPUWarning() {
            var showWarning = Backend.getSetting("warnings/noGPU", true)
            if (showWarning) {
                noGPUDialog.open()
            }
        }

        function onSavedDecoderUnavailable(decoderId) {
            root.missingDecoderName = Backend.getDecoderDisplayName(decoderId)
            decoderUnavailableDialog.open()
        }
    }
    
    // Menu Bar
    menuBar: MenuBar {
        id: mainMenuBar
        
        background: Rectangle {
            implicitHeight: 40
            color: palette.window

            // Timeline selector (multiple timelines per project), RIGHT of the
            // decoder combo, with the Manage Timelines button on its right.
            ComboBox {
                id: timelineCombo
                objectName: "timelineCombo"
                anchors.right: manageTimelinesButton.left
                anchors.rightMargin: 2
                anchors.verticalCenter: parent.verticalCenter
                width: 180
                visible: isProjectOpen
                enabled: isProjectOpen

                textRole: "label"
                model: {
                    var s = root.timelineStoreRef
                    if (!s) return []
                    s.revision
                    return s.comboModel()
                }
                currentIndex: {
                    var s = root.timelineStoreRef
                    if (!s) return -1
                    s.revision
                    return s.comboIndexFor(s.activeId)
                }

                onActivated: function(index) {
                    var s = root.timelineStoreRef
                    if (s && index >= 0 && index < s.order.length)
                        root.switchTimeline(s.order[index])
                }

                // the active timeline's notes (Project Settings > Timelines)
                ToolTip.visible: hovered
                ToolTip.text: {
                    var s = root.timelineStoreRef
                    if (!s) return "Active timeline"
                    s.revision
                    var it = s.activeItem()
                    return (it && it.comment) ? it.comment : "Active timeline"
                }
            }

            ToolButton {
                id: manageTimelinesButton
                objectName: "manageTimelinesButton"
                anchors.right: workspaceButtonsRow.left
                anchors.rightMargin: 15
                anchors.verticalCenter: parent.verticalCenter
                visible: isProjectOpen
                enabled: isProjectOpen
                text: "☰"
                font.pixelSize: 14
                ToolTip.visible: hovered
                ToolTip.text: "Manage Timelines"
                onClicked: root.openTimelineSettings()
            }

            // Decoder selection ComboBox
            ComboBox {
                id: decoderComboBox
                anchors.right: timelineCombo.left
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                width: 180
                enabled: isProjectOpen
                opacity: isProjectOpen ? 1.0 : 0.5

                model: Backend.availableDecoders
                currentIndex: {
                    var pref = Backend.preferredDecoder
                    var idx = Backend.availableDecoders.indexOf(pref)
                    return idx >= 0 ? idx : 0
                }

                displayText: Backend.getDecoderDisplayName(currentText)

                delegate: ItemDelegate {
                    width: parent.width
                    text: Backend.getDecoderDisplayName(modelData)
                    highlighted: decoderComboBox.highlightedIndex === index
                }

                ToolTip.visible: hovered
                ToolTip.text: "Hardware decoder: " + Backend.getDecoderDisplayName(currentText)

                onActivated: {
                    Backend.preferredDecoder = currentText
                }

                Component.onCompleted: GpuMonitor.setActiveDecoder(currentText)
            }

            // Live decode load readout for whichever decoder is currently
            // selected above - answers "is it actually using the GPU I
            // picked, and how much" without needing a separate nvidia-smi
            // terminal.
            Text {
                id: gpuLoadLabel
                anchors.right: decoderComboBox.left
                anchors.rightMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                visible: isProjectOpen && text.length > 0
                text: GpuMonitor.loadText
                color: palette.windowText
                opacity: 0.75
                font.pixelSize: 11
                font.family: "Monospace"

                Connections {
                    target: Backend
                    function onPreferredDecoderChanged() {
                        GpuMonitor.setActiveDecoder(Backend.preferredDecoder)
                    }
                }
            }

            // AI control indicator + pause button (AiControl; next to the
            // GPU load readout).
            AiStatusIndicator {
                id: aiStatusIndicator
                onClicked: settingsWindow.showAiPage()
                anchors.right: gpuLoadLabel.left
                anchors.rightMargin: gpuLoadLabel.visible ? 12 : 0
                anchors.verticalCenter: parent.verticalCenter
            }

            // Workspace buttons
            Row {
                id: workspaceButtonsRow
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.rightMargin: 10
                anchors.topMargin: 0
                spacing: 2
                height: parent.height + 10 
                
                enabled: isProjectOpen
                opacity: isProjectOpen ? 1.0 : 0.3

                
                // "Audio" is hidden until it offers more than the mixer that
                // the Editing workspace already shows (its StackLayout page
                // and the "Audio" case below are kept for when it returns).
                Repeater {
                    model: ["Logging", "Editing", "Effects", "Colour", "Render"]
                    
                    Rectangle {
                        width: Math.max(75, workspaceName.implicitWidth + 16)
                        height: 35
                        color: (modelData === root.currentWorkspace && isProjectOpen) ? "#3daee9" : (ma.containsMouse && isProjectOpen ? "#4a4f55" : "#31363b")
                        radius: 3

                        Accessible.role: Accessible.Button
                        Accessible.name: "Workspace " + modelData

                        Text {
                            id: workspaceName
                            anchors.centerIn: parent
                            text: modelData === "Render" ? "Render & Jobs" : modelData
                            color: "white"
                            font.pixelSize: 13
                        }
                        
                        MouseArea {
                            id: ma
                            anchors.fill: parent
                            hoverEnabled: true
                            onClicked: {
                                if (isProjectOpen) {
                                    root.currentWorkspace = modelData
                                }
                            }
                        }
                    }
                }
            }
        }

        // The application menu (like DaVinci Resolve's): About, Settings, Quit.
        Menu {
            id: appMenu
            objectName: "appMenu"
            title: "GPU Cine Studio"
            width: 300

            MenuItem {
                objectName: "menuAbout"
                text: "About GPU Cine Studio"
                onTriggered: aboutWindow.show()
            }

            MenuSeparator {}

            MenuItem {
                objectName: "menuSettings"
                // App-wide preferences (decoder/encoder, debug log) -
                // unlike "Project Settings..." in File, these are global
                // and available with no project open.
                text: root.shortcutMenuText("Settings...", "open_settings")
                onTriggered: settingsWindow.show()
            }

            MenuSeparator {}

            MenuItem {
                objectName: "menuQuit"
                text: root.shortcutMenuText("Quit GPU Cine Studio", "quit")
                onTriggered: root.close()
            }
        }

        Menu {
            title: "&File"
            
            MenuItem {
                text: root.shortcutMenuText("New", "new_project")
                onTriggered: root.guardUnsaved("creating a new project", function() {
                    newProjectWindow.isNewProject = true
                    newProjectWindow.show()
                })
            }

            MenuItem {
                text: "Open Project"
                onTriggered: root.guardUnsaved("opening another project", function() { openProjectDialog.open() })
            }

            MenuItem {
                text: "Import Kdenlive Project..."
                onTriggered: root.guardUnsaved("importing a project", function() { importKdenliveWindow.show() })
            }

            // --- JAVÍTVA: Open Recent (Fájl Menü) Qt.callLater használattal ---
            Menu {
                id: recentFileMenu
                title: "Open Recent"
                enabled: Backend.recentProjects.length > 0
                
                Instantiator {
                    model: Backend.recentProjects
                    delegate: MenuItem {
                        text: modelData.name
                        onTriggered: {
                            // Késleltetjük a betöltést, hogy a menü bezáródhasson
                            root.guardUnsaved("opening another project", function() {
                                Qt.callLater(root.loadProject, modelData.path)
                            })
                        }
                    }
                    onObjectAdded: function(index, object) { recentFileMenu.insertItem(index, object) }
                    onObjectRemoved: function(index, object) { recentFileMenu.removeItem(object) }
                }
            }

            MenuSeparator {}

            MenuItem {
                text: "Import Timeline..."
                enabled: isProjectOpen
                opacity: enabled ? 1.0 : 0.5
                onTriggered: timelineImportDialog.pick()
            }

            MenuItem {
                text: "Export Timeline..."
                enabled: isProjectOpen
                opacity: enabled ? 1.0 : 0.5
                onTriggered: timelineExportDialog.present()
            }

            MenuSeparator {}
			
			MenuItem {
                text: root.shortcutMenuText("Save", "save")
                enabled: isProjectOpen
                opacity: enabled ? 1.0 : 0.5
                onTriggered: saveProject()
            }

            MenuItem {
                text: root.shortcutMenuText("Save As...", "save_as")
                enabled: isProjectOpen
                opacity: enabled ? 1.0 : 0.5
                onTriggered: saveAsWindow.show()
            }

            MenuSeparator {}

            MenuItem {
                text: "Missing Media..."
                enabled: isProjectOpen && Backend.mediaAvailability.missingCount > 0
                opacity: enabled ? 1.0 : 0.5
                onTriggered: root.openMissingMediaDialog()
            }

            MenuItem {
                text: "Project Settings..."
                enabled: isProjectOpen
                opacity: enabled ? 1.0 : 0.5
                onTriggered: {
                    newProjectWindow.isNewProject = false
                    newProjectWindow.show()
                }
            }

        }
        
        // Undo / redo and the cutting operations; every key shown is the one
        // set in Settings > Keyboard. Off where the action does nothing.
        Menu {
            id: editMenu
            objectName: "editMenu"
            title: "&Edit"
            width: 330
            readonly property var panel: root.timelinePanelRef
            // Undo works in Editing / Effects / Colour, cutting where the timeline is shown.
            readonly property bool history: root.isProjectOpen && root.isTimelineWorkspace && !!panel
            readonly property bool cutting: root.shortcutEditingScope && !root.isColourWorkspace && !!panel
            // Split One / trim on a locked active track, delete of a locked clip: off.
            readonly property bool activeLocked: !!panel && panel.lockRevision >= 0 && !panel.splitAllTracksMode
                                                 && panel.isTrackLocked(panel.activeTrackId)

            MenuItem {
                objectName: "menuUndo"
                text: root.shortcutMenuText("Undo" + (enabled ? " " + editMenu.panel.undoHistory.undoLabel : ""), "undo")
                enabled: editMenu.history && editMenu.panel.canUndo
                onTriggered: root.runAction("undo")
            }
            MenuItem {
                objectName: "menuRedo"
                text: root.shortcutMenuText("Redo" + (enabled ? " " + editMenu.panel.undoHistory.redoLabel : ""), "redo")
                enabled: editMenu.history && editMenu.panel.canRedo
                onTriggered: root.runAction("redo")
            }
            MenuItem {
                objectName: "menuHistory"
                text: "History..."
                enabled: root.isProjectOpen && !!editMenu.panel
                onTriggered: { historyWindow.show(); historyWindow.raise() }
            }
            MenuItem {
                objectName: "menuFindSaid"
                text: root.shortcutMenuText("Find in Transcripts...", "find_said")
                enabled: root.isProjectOpen && !!editMenu.panel
                onTriggered: root.runAction("find_said")
            }

            MenuSeparator {}

            MenuItem {
                objectName: "menuCut"
                text: root.shortcutMenuText("Cut", "cut")
                enabled: root.canClipboard("cut")
                onTriggered: root.runAction("cut")
            }
            MenuItem {
                objectName: "menuCopy"
                text: root.shortcutMenuText("Copy", "copy")
                enabled: root.canClipboard("copy")
                onTriggered: root.runAction("copy")
            }
            MenuItem {
                objectName: "menuPaste"
                text: root.shortcutMenuText("Paste", "paste")
                enabled: root.canClipboard("paste")
                onTriggered: root.runAction("paste")
            }
            MenuItem {
                objectName: "menuPasteAttributes"
                text: root.shortcutMenuText("Paste Attributes...", "paste_attributes")
                enabled: root.canClipboard("paste_attributes")
                onTriggered: root.runAction("paste_attributes")
            }

            MenuSeparator {}

            MenuItem {
                objectName: "menuSplit"
                text: root.shortcutMenuText("Split at Playhead", "split")
                enabled: editMenu.cutting && !editMenu.activeLocked
                onTriggered: root.runAction("split")
            }
            MenuItem {
                objectName: "menuTrimStart"
                text: root.shortcutMenuText("Trim Start to Playhead", "trim_start")
                enabled: editMenu.cutting && !editMenu.activeLocked
                onTriggered: root.runAction("trim_start")
            }
            MenuItem {
                objectName: "menuTrimEnd"
                text: root.shortcutMenuText("Trim End to Playhead", "trim_end")
                enabled: editMenu.cutting && !editMenu.activeLocked
                onTriggered: root.runAction("trim_end")
            }
            MenuItem {
                objectName: "menuDeleteClip"
                text: root.shortcutMenuText("Delete Selected Clip", "delete_clip")
                enabled: editMenu.cutting && editMenu.panel.selectedClipId !== ""
                         && !editMenu.panel.lockedClipIds.has(editMenu.panel.selectedClipId)
                onTriggered: root.runAction("delete_clip")
            }
            MenuItem {
                objectName: "menuSelectAtPlayhead"
                text: root.shortcutMenuText("Select Clip Under Playhead", "select_at_playhead")
                enabled: editMenu.cutting
                onTriggered: root.runAction("select_at_playhead")
            }

            MenuSeparator {}

            MenuItem {
                objectName: "menuSplitAll"
                text: root.shortcutMenuText("Split All Tracks", "toggle_split_mode")
                enabled: editMenu.cutting
                checkable: true
                checked: !!editMenu.panel && editMenu.panel.splitAllTracksMode
                // a click breaks the binding: run the action, then bind again
                onTriggered: {
                    root.runAction("toggle_split_mode")
                    checked = Qt.binding(function() { return !!editMenu.panel && editMenu.panel.splitAllTracksMode })
                }
            }
            MenuItem {
                objectName: "menuRipple"
                text: root.shortcutMenuText("Ripple Edit", "toggle_ripple")
                enabled: editMenu.cutting
                checkable: true
                checked: !!editMenu.panel && editMenu.panel.rippleEditEnabled
                // a click breaks the binding: run the action, then bind again
                onTriggered: {
                    root.runAction("toggle_ripple")
                    checked = Qt.binding(function() { return !!editMenu.panel && editMenu.panel.rippleEditEnabled })
                }
            }
            MenuItem {
                objectName: "menuRippleAll"
                text: root.shortcutMenuText("Ripple All Tracks", "toggle_ripple_all_tracks")
                enabled: editMenu.cutting
                checkable: true
                checked: !!editMenu.panel && editMenu.panel.rippleAllTracks
                // a click breaks the binding: run the action, then bind again
                onTriggered: {
                    root.runAction("toggle_ripple_all_tracks")
                    checked = Qt.binding(function() { return !!editMenu.panel && editMenu.panel.rippleAllTracks })
                }
            }
        }

        Menu {
            id: timelineMenu
            objectName: "timelineMenu"
            title: "&Timeline"

            MenuItem {
                text: "Manage Timelines..."
                enabled: isProjectOpen
                opacity: enabled ? 1.0 : 0.5
                onTriggered: root.openTimelineSettings()
            }
            MenuItem {
                text: "Link Timeline of Another Project..."
                enabled: isProjectOpen
                opacity: enabled ? 1.0 : 0.5
                onTriggered: linkTimelineDialog.pick("")
            }
            MenuItem {
                objectName: "menuTranscribeSelected"
                readonly property string clip: root.timelinePanelRef ? root.timelinePanelRef.selectedClipId : ""
                text: "Transcribe Selected Clips in Logging"
                enabled: isProjectOpen && clip !== "" && editingWorkspaceLoader.item.filesOfClips([clip]).length > 0
                opacity: enabled ? 1.0 : 0.5
                onTriggered: editingWorkspaceLoader.item.transcribeClips(clip, root.timelinePanelRef.selectedClipIds)
            }
            MenuItem {
                objectName: "menuTranscribeTimeline"
                text: "Transcribe the Timeline's Clips"
                enabled: isProjectOpen && !!editingWorkspaceLoader.item
                opacity: enabled ? 1.0 : 0.5
                onTriggered: if (editingWorkspaceLoader.item.transcribeTimeline() > 0) root.showTranscriptJobs()
            }
            MenuItem {
                objectName: "menuTranscribeAll"
                text: "Transcribe All Files of the Project Bin"
                enabled: isProjectOpen && !!editingWorkspaceLoader.item
                opacity: enabled ? 1.0 : 0.5
                onTriggered: { editingWorkspaceLoader.item.transcribeAll(); root.showTranscriptJobs() }
            }
            MenuSeparator {}
            MenuItem {
                objectName: "menuSubtitlesCreate"
                text: "Create Subtitles from Transcripts"
                enabled: isProjectOpen && !!root.timelinePanelRef
                opacity: enabled ? 1.0 : 0.5
                onTriggered: { root.showSubtitleRows(); root.timelinePanelRef.subtitles.createFromMenu() }
            }
            MenuItem {
                text: "Load Subtitles (.srt)..."
                enabled: isProjectOpen && !!root.timelinePanelRef
                opacity: enabled ? 1.0 : 0.5
                onTriggered: subtitleFileDialog.open()
            }
            MenuItem {
                objectName: "menuSubtitlesEmpty"
                text: "Add an Empty Subtitle Track"
                enabled: isProjectOpen && !!root.timelinePanelRef
                opacity: enabled ? 1.0 : 0.5
                onTriggered: { root.showSubtitleRows(); root.timelinePanelRef.subtitles.add("", []) }
            }
        }

        Menu {
            title: "&Help"

            MenuItem {
                text: "GPU Information"
                onTriggered: gpuInfoDialog.show()
            }

            MenuItem {
                objectName: "menuCheckUpdates"
                text: "Check for Updates..."
                onTriggered: updateDialog.present(true)
            }

            MenuItem {
                objectName: "menuReportProblem"
                text: "Report a Problem..."
                onTriggered: root.reportProblem(false)
            }
        }
    }

    // Main content area
    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // A newer release was found (UpdateChecker): one line, never a window
        // that pops up over the work.
        Rectangle {
            objectName: "updateNotice"
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            visible: Updates.notice
            color: "#1d3b4d"
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 8
                spacing: 8
                Label {
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    color: "#eff0f1"
                    font.pixelSize: 12
                    text: "GPU Cine Studio " + Updates.version.replace(/^v/, "") + " is available. You have " + Backend.appVersion + "."
                }
                Button {
                    objectName: "updateDetails"
                    implicitHeight: 24
                    focusPolicy: Qt.NoFocus
                    text: "What's New..."
                    onClicked: updateDialog.present(false)
                }
                Button {
                    objectName: "updateLater"
                    implicitHeight: 24
                    focusPolicy: Qt.NoFocus
                    text: "Later"
                    onClicked: Updates.later()
                }
            }
        }

        // Toolbar
        ToolBar {
            Layout.fillWidth: true
            Layout.preferredHeight: 42

            background: Rectangle {
                color: "#202326"
                Rectangle {
                    width: parent.width
                    height: 1
                    anchors.bottom: parent.bottom
                    color: "#5d6066"
                }
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 2

                Rectangle {
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 24
                    color: "#5d6066"
                }

                // New button
                ToolButton {
                    id: newBtn
                    icon.source: "qrc:/icons/document-new.svg"
                    icon.color: "#eff0f1"
                    icon.width: 20
                    icon.height: 20
                    text: "New"
                    display: AbstractButton.TextBesideIcon
                    ToolTip.visible: hovered
                    ToolTip.text: "New Project" + root.shortcutHint("new_project")
                    onClicked: root.guardUnsaved("creating a new project", function() {
                        newProjectWindow.isNewProject = true
                        newProjectWindow.show()
                    })

                    background: Rectangle {
                        radius: 3
                        color: "transparent"
                        border.color: newBtn.hovered ? "#3daee9" : "transparent"
                        border.width: 1

                        Behavior on border.color {
                            enabled: !newBtn.hovered
                            ColorAnimation { duration: 100 }
                        }
                    }
                }

                // Open button - Split button
                Item {
                    id: openSplitButton
                    Layout.preferredWidth: openMainContent.implicitWidth + separatorLine.width + openDropdownContent.implicitWidth + 8
                    Layout.preferredHeight: 32

                    property bool isHovered: openMainArea.containsMouse || openDropdownArea.containsMouse
                    property bool isPressed: openMainArea.pressed || openDropdownArea.pressed

                    // Közös keret
                    Rectangle {
                        id: openButtonBorder
                        anchors.fill: parent
                        radius: 3
                        color: "transparent"
                        border.color: "transparent"
                        border.width: 1

                        states: [
                            State {
                                name: "hovered"
                                when: openSplitButton.isHovered
                                PropertyChanges { target: openButtonBorder; border.color: "#3daee9" }
                            }
                        ]

                        transitions: [
                            Transition {
                                from: "hovered"
                                to: ""
                                ColorAnimation {
                                    property: "border.color"
                                    duration: 100
                                }
                            }
                        ]
                    }

                    Row {
                        spacing: 0
                        anchors.fill: parent
                        anchors.leftMargin: 4
                        anchors.rightMargin: 4

                        // Open main button content
                        Item {
                            id: openMainContent
                            implicitWidth: openIcon.width + openText.width + 12
                            width: implicitWidth
                            height: parent.height

                            Row {
                                anchors.centerIn: parent
                                spacing: 6

                                Image {
                                    id: openIcon
                                    source: "qrc:/icons/document-open.svg"
                                    sourceSize.width: 20
                                    sourceSize.height: 20
                                    width: 20
                                    height: 20
                                    anchors.verticalCenter: parent.verticalCenter
                                }

                                Text {
                                    id: openText
                                    text: "Open ..."
                                    color: "#eff0f1"
                                    font.pixelSize: 13
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                            }

                            MouseArea {
                                id: openMainArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.guardUnsaved("opening another project", function() { openProjectDialog.open() })
                            }

                            ToolTip {
                                visible: openMainArea.containsMouse
                                text: "Open Project"
                            }
                        }

                        // Függőleges elválasztó vonal
                        Rectangle {
                            id: separatorLine
                            width: 1
                            height: parent.height
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            color: "#3daee9"
                            visible: openSplitButton.isHovered
                        }

                        // Dropdown button content
                        Item {
                            id: openDropdownContent
                            implicitWidth: 20
                            width: implicitWidth
                            height: parent.height
                            
                            // Letiltjuk, ha nincs előzmény (megakadályozza az üres menüt)
                            enabled: Backend.recentProjects.length > 0
                            opacity: enabled ? 1.0 : 0.5

                            Text {
                                text: "›"
                                color: "#eff0f1"
                                font.pixelSize: 22
                                font.weight: Font.Light
                                rotation: 90
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.horizontalCenter: parent.horizontalCenter
                                anchors.horizontalCenterOffset: 2
                            }

                            MouseArea {
                                id: openDropdownArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: recentToolbarMenu.open()
                            }

                            ToolTip {
                                visible: openDropdownArea.containsMouse && !recentToolbarMenu.visible
                                text: "Recent Projects"
                            }

                            // --- JAVÍTVA: Toolbar Dropdown Qt.callLater használattal ---
                            Menu {
                                id: recentToolbarMenu
                                x: -(openMainContent.implicitWidth + separatorLine.width + 4)
                                y: openSplitButton.height

                                Instantiator {
                                    model: Backend.recentProjects
                                    delegate: MenuItem {
                                        text: modelData.name
                                        onTriggered: {
                                            // Késleltetjük a betöltést itt is
                                            root.guardUnsaved("opening another project", function() {
                                                Qt.callLater(root.loadProject, modelData.path)
                                            })
                                        }
                                    }
                                    onObjectAdded: function(index, object) { recentToolbarMenu.insertItem(index, object) }
                                    onObjectRemoved: function(index, object) { recentToolbarMenu.removeItem(object) }
                                }
                            }
                        }
                    }
                }

                // Save button
                ToolButton {
                    id: saveBtn
                    enabled: isProjectOpen
                    opacity: enabled ? 1.0 : 0.3
                    icon.source: "qrc:/icons/document-save.svg"
                    icon.color: "#eff0f1"
                    icon.width: 20
                    icon.height: 20
                    text: "Save"
                    display: AbstractButton.TextBesideIcon
                    ToolTip.visible: hovered
                    ToolTip.text: "Save Project" + root.shortcutHint("save")
                    onClicked: saveProject()

                    background: Rectangle {
                        radius: 3
                        color: "transparent"
                        border.color: (saveBtn.hovered && saveBtn.enabled) ? "#3daee9" : "transparent"
                        border.width: 1

                        Behavior on border.color {
                            enabled: !saveBtn.hovered
                            ColorAnimation { duration: 100 }
                        }
                    }
                }

                // Autosave status indicator (plan_autosave.md 4.7) - directly
                // beside the Save button, small and grey, so it does not
                // stretch the toolbar.
                Text {
                    id: autosaveStatusLabel
                    visible: root.autosaveStatusText !== ""
                    text: root.autosaveStatusText
                    color: root.autosaveStatusText === "Autosave FAILED" ? "#f0b030" : "#888888"
                    font.pixelSize: 11
                    Layout.alignment: Qt.AlignVCenter
                }

                Text {
                    visible: root.mediaStatusText !== ""
                    text: root.mediaStatusText
                    color: "#6cc06c"
                    font.pixelSize: 11
                    Layout.alignment: Qt.AlignVCenter
                }

                // Separator
                Rectangle {
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 24
                    color: "#5d6066"
                }

                // Undo button
                ToolButton {
                    id: undoBtn
                    // Clicking a focusable control steals keyboard focus
                    // from the editing workspace, which is where Delete/S
                    // (deleteSelectedClip/splitAtPlayhead) are bound via
                    // Keys.onPressed - without this, pressing Delete right
                    // after clicking Undo/Redo does nothing (the key event
                    // never reaches that handler) until something else
                    // (e.g. clicking Play) happens to hand focus back.
                    focusPolicy: Qt.NoFocus
                    enabled: isProjectOpen && !!root.timelinePanelRef && root.timelinePanelRef.canUndo
                    opacity: enabled ? 1.0 : 0.3
                    icon.source: "qrc:/icons/edit-undo.svg"
                    icon.color: "#eff0f1"
                    icon.width: 20
                    icon.height: 20
                    text: "Undo"
                    display: AbstractButton.TextBesideIcon
                    ToolTip.visible: hovered
                    ToolTip.text: "Undo" + root.shortcutHint("undo")
                    onClicked: if (root.timelinePanelRef) root.timelinePanelRef.undo()

                    background: Rectangle {
                        radius: 3
                        color: "transparent"
                        border.color: (undoBtn.hovered && undoBtn.enabled) ? "#3daee9" : "transparent"
                        border.width: 1

                        Behavior on border.color {
                            enabled: !undoBtn.hovered
                            ColorAnimation { duration: 100 }
                        }
                    }
                }

                // Redo button
                ToolButton {
                    id: redoBtn
                    // See undoBtn's comment above.
                    focusPolicy: Qt.NoFocus
                    enabled: isProjectOpen && !!root.timelinePanelRef && root.timelinePanelRef.canRedo
                    opacity: enabled ? 1.0 : 0.3
                    icon.source: "qrc:/icons/edit-redo.svg"
                    icon.color: "#eff0f1"
                    icon.width: 20
                    icon.height: 20
                    text: "Redo"
                    display: AbstractButton.TextBesideIcon
                    ToolTip.visible: hovered
                    ToolTip.text: "Redo" + root.shortcutHint("redo")
                    onClicked: if (root.timelinePanelRef) root.timelinePanelRef.redo()

                    background: Rectangle {
                        radius: 3
                        color: "transparent"
                        border.color: (redoBtn.hovered && redoBtn.enabled) ? "#3daee9" : "transparent"
                        border.width: 1

                        Behavior on border.color {
                            enabled: !redoBtn.hovered
                            ColorAnimation { duration: 100 }
                        }
                    }
                }

                // Cut button
                ToolButton {
                    id: cutBtn
                    opacity: enabled ? 1.0 : 0.3
                    icon.source: "qrc:/icons/edit-cut.svg"
                    icon.color: "#eff0f1"
                    icon.width: 20
                    icon.height: 20
                    text: "Cut"
                    display: AbstractButton.TextBesideIcon
                    ToolTip.visible: hovered
                    ToolTip.text: "Cut" + root.shortcutHint("cut")
                    focusPolicy: Qt.NoFocus
                    enabled: root.canClipboard("cut")
                    onClicked: root.runAction("cut")

                    background: Rectangle {
                        radius: 3
                        color: "transparent"
                        border.color: (cutBtn.hovered && cutBtn.enabled) ? "#3daee9" : "transparent"
                        border.width: 1

                        Behavior on border.color {
                            enabled: !cutBtn.hovered
                            ColorAnimation { duration: 100 }
                        }
                    }
                }

                // Copy button
                ToolButton {
                    id: copyBtn
                    opacity: enabled ? 1.0 : 0.3
                    icon.source: "qrc:/icons/edit-copy.svg"
                    icon.color: "#eff0f1"
                    icon.width: 20
                    icon.height: 20
                    text: "Copy"
                    display: AbstractButton.TextBesideIcon
                    ToolTip.visible: hovered
                    ToolTip.text: "Copy" + root.shortcutHint("copy")
                    focusPolicy: Qt.NoFocus
                    enabled: root.canClipboard("copy")
                    onClicked: root.runAction("copy")

                    background: Rectangle {
                        radius: 3
                        color: "transparent"
                        border.color: (copyBtn.hovered && copyBtn.enabled) ? "#3daee9" : "transparent"
                        border.width: 1

                        Behavior on border.color {
                            enabled: !copyBtn.hovered
                            ColorAnimation { duration: 100 }
                        }
                    }
                }

                // Paste button
                ToolButton {
                    id: pasteBtn
                    opacity: enabled ? 1.0 : 0.3
                    icon.source: "qrc:/icons/edit-paste.svg"
                    icon.color: "#eff0f1"
                    icon.width: 20
                    icon.height: 20
                    text: "Paste"
                    display: AbstractButton.TextBesideIcon
                    ToolTip.visible: hovered
                    ToolTip.text: "Paste" + root.shortcutHint("paste")
                    focusPolicy: Qt.NoFocus
                    enabled: root.canClipboard("paste")
                    onClicked: root.runAction("paste")

                    background: Rectangle {
                        radius: 3
                        color: "transparent"
                        border.color: (pasteBtn.hovered && pasteBtn.enabled) ? "#3daee9" : "transparent"
                        border.width: 1

                        Behavior on border.color {
                            enabled: !pasteBtn.hovered
                            ColorAnimation { duration: 100 }
                        }
                    }
                }

                // Spacer
                Item {
                    Layout.fillWidth: true
                }
            }
        }

        // Workspace content
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            // Welcome Screen
            Rectangle {
                id: welcomeScreen
                anchors.fill: parent
                color: "#1a1c1e"
                visible: !isProjectOpen
                z: 100

                ColumnLayout {
                    anchors.centerIn: parent
                    spacing: 30

                    // Logo és Cím
                    ColumnLayout {
                        Layout.alignment: Qt.AlignHCenter
                        spacing: 10
                        
                        Image {
                            Layout.alignment: Qt.AlignHCenter
                            source: "qrc:/icons/app_icon.svg"
                            sourceSize.width: 128
                            sourceSize.height: 128
                            smooth: true
                        }

                        Text {
                            text: "GPU Cine Studio"
                            color: "#eff0f1"
                            font.pixelSize: 32
                            font.bold: true
                            Layout.alignment: Qt.AlignHCenter
                        }

                        Text {
                            text: "Hardware Accelerated Video Editor"
                            color: "#888888"
                            font.pixelSize: 16
                            Layout.alignment: Qt.AlignHCenter
                        }
                    }

                    // Gombok
                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter
                        spacing: 20

                        // New Project Big Button
                        Button {
                            objectName: "newProjectButton"
                            Accessible.name: "New Project"
                            Layout.preferredWidth: 160
                            Layout.preferredHeight: 50

                            background: Rectangle {
                                color: parent.down ? "#3daee9" : "#31363b"
                                border.color: "#3daee9"
                                border.width: 2
                                radius: 4
                            }
                            
                            contentItem: RowLayout {
                                spacing: 10
                                anchors.centerIn: parent
                                Image { 
                                    source: "qrc:/icons/document-new.svg"
                                    sourceSize: Qt.size(24,24)
                                }
                                Text { 
                                    text: "New Project"
                                    color: "white"
                                    font.bold: true
                                    font.pixelSize: 14
                                }
                            }

                            onClicked: root.guardUnsaved("creating a new project", function() {
                                newProjectWindow.isNewProject = true
                                newProjectWindow.show()
                            })
                        }

                        // Open Project Big Button
                        Button {
                            objectName: "openProjectButton"
                            Accessible.name: "Open Project"
                            Layout.preferredWidth: 160
                            Layout.preferredHeight: 50

                            background: Rectangle {
                                color: parent.down ? "#4a4f55" : "#31363b"
                                border.color: "#5d6066"
                                border.width: 1
                                radius: 4
                            }
                            
                            contentItem: RowLayout {
                                spacing: 10
                                anchors.centerIn: parent
                                Image { 
                                    source: "qrc:/icons/document-open.svg"
                                    sourceSize: Qt.size(24,24)
                                }
                                Text { 
                                    text: "Open Project"
                                    color: "white"
                                    font.bold: true
                                    font.pixelSize: 14
                                }
                            }

                            onClicked: root.guardUnsaved("opening another project", function() { openProjectDialog.open() })
                        }
                    }
                    
                    // Recent Projects List
                    ColumnLayout {
                        Layout.alignment: Qt.AlignHCenter
                        Layout.topMargin: 20
                        spacing: 10
                        visible: Backend.recentProjects.length > 0

                        Text {
                            text: "Recent Projects"
                            color: "#eff0f1"
                            font.bold: true
                            font.pixelSize: 14
                        }

                        ListView {
                            Layout.preferredWidth: 400
                            Layout.preferredHeight: Math.min(200, contentHeight)
                            model: Backend.recentProjects
                            clip: true
                            
                            delegate: Rectangle {
                                width: 400
                                // Was 40 - too short for the two-line
                                // content below (name + path, 10px
                                // margins top/bottom), so the hover
                                // highlight didn't reach under the
                                // path text and visually overlapped
                                // the next row (confirmed via
                                // screenshot - the highlight rectangle
                                // was offset from its own row's text).
                                height: 52
                                color: mouseArea.containsMouse ? "#2a2d30" : "transparent"
                                radius: 4

                                objectName: "recentProject_" + modelData.name
                                Accessible.role: Accessible.ListItem
                                Accessible.name: "Open recent project " + modelData.name
                                
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.margins: 10
                                    spacing: 10
                                    
                                    Image {
                                        source: "qrc:/icons/document-open.svg"
                                        sourceSize: Qt.size(16,16)
                                        opacity: 0.7
                                    }
                                    
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 2
                                        
                                        Text {
                                            text: modelData.name
                                            color: "#3daee9"
                                            font.bold: true
                                            font.pixelSize: 13
                                        }
                                        
                                        Text {
                                            text: modelData.path
                                            color: "#888888"
                                            font.pixelSize: 11
                                            elide: Text.ElideMiddle
                                            Layout.fillWidth: true
                                        }
                                    }
                                    
                                    Text {
                                        text: modelData.lastOpened ? modelData.lastOpened.split("T")[0] : ""
                                        color: "#555"
                                        font.pixelSize: 11
                                    }
                                }
                                
                                MouseArea {
                                    id: mouseArea
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: root.guardUnsaved("opening another project", function() { loadProject(modelData.path) })
                                }
                            }
                        }
                    }

                    Text {
                        visible: Backend.recentProjects.length === 0
                        text: "No recent projects found."
                        color: "#555"
                        font.italic: true
                        Layout.alignment: Qt.AlignHCenter
                        Layout.topMargin: 20
                    }
                }
            }

            // Workspaces Stack
            StackLayout {
                anchors.fill: parent
                visible: isProjectOpen
                
                currentIndex: {
                    switch(root.currentWorkspace) {
                        case "Logging": return 0
                        case "Editing": return 1
                        case "Audio": return 2
                        // Effects reuses EditingWorkspace's own instance
                        // (same timeline, undo stack, project bin, native
                        // video window) under a different layout - see
                        // EditingWorkspace.qml's layoutMode property -
                        // rather than a second, duplicate-state copy.
                        case "Effects": return 1
                        // Colour: same instance again (layoutMode "colour").
                        case "Colour": return 1
                        case "Render": return 3
                        default: return 0
                    }
                }

                onCurrentIndexChanged: {
                    if (currentIndex === 0 && loggingWorkspaceLoader.item) {
                        root.focusWorkspace(loggingWorkspaceLoader.item)
                    } else if (currentIndex === 1 && editingWorkspaceLoader.item) {
                        root.focusWorkspace(editingWorkspaceLoader.item)
                    }
                }

                Loader {
                    id: loggingWorkspaceLoader
                    source: "LoggingWorkspace.qml"
                    asynchronous: true
                    onStatusChanged: checkCleanupAndQuit()
                }

                Loader {
                    id: editingWorkspaceLoader
                    objectName: "editingWorkspaceLoader"
                    source: "EditingWorkspace.qml"
                    asynchronous: true
                    onStatusChanged: checkCleanupAndQuit()
                    onLoaded: {
                        if (root.isTimelineWorkspace) {
                            root.focusWorkspace(item)
                        }
                        if (root.pendingNewTimeline) {
                            var pn = root.pendingNewTimeline
                            Qt.callLater(function() {
                                if (root.pendingNewTimeline !== pn) return   // another project was opened meanwhile
                                root.initNewProjectTimeline(pn)
                                if (item.timelineEngine)
                                    item.timelineEngine.setProjectDir(Backend.getSetting("project/location", ""))
                                root.saveProject()
                            })
                        }
                        if (root.pendingProjectOpen) {
                            var po = root.pendingProjectOpen
                            root.pendingProjectOpen = null
                            Qt.callLater(function() { root.loadProjectFrom(po.filePath, po.contentPath) })
                        }
                    }
                }

                // Keeps EditingWorkspace's layoutMode in sync even while
                // the Loader is still (asynchronously) resolving `item` -
                // a plain onCurrentWorkspaceChanged handler would miss
                // that case since `item` can be null at the moment the
                // tab is clicked.
                Binding {
                    target: editingWorkspaceLoader.item
                    property: "layoutMode"
                    value: root.currentWorkspace === "Effects" ? "effects"
                         : root.currentWorkspace === "Colour" ? "colour" : "editing"
                    when: editingWorkspaceLoader.item !== null
                }

                Item {
                    Text {
                        anchors.centerIn: parent
                        text: "Audio Workspace\n(coming soon)"
                        color: "#888888"
                        font.pixelSize: 20
                        horizontalAlignment: Text.AlignHCenter
                    }
                }

                Loader {
                    id: renderWorkspaceLoader
                    source: "render/RenderWorkspace.qml"
                    asynchronous: true
                    onStatusChanged: checkCleanupAndQuit()
                }
            }
        }
    }
    // Connection approval (AiControl.askBeforeConnect): "AI client <name>
    // wants to connect to this window - Allow / Deny". Never raises or
    // activates the window and never takes keyboard focus (the user may be
    // working in another app). Queued requests are shown one at a time; no
    // answer -> auto-deny after AiControl.askTimeoutMs.
    // A NON-modal Popup in the overlay layer (focus: false) stacked above
    // every in-scene modal Popup/Dialog (z), so its buttons stay usable
    // while one of those is open (a plain item under a modal popup's dimmer
    // gets no input).
    Popup {
        id: aiApprovalPrompt
        objectName: "aiApprovalPrompt"
        parent: Overlay.overlay
        visible: AiControl.approvalPending
        modal: false
        dim: false
        focus: false
        closePolicy: Popup.NoAutoClose
        z: 100000
        x: parent ? parent.width - width - 16 : 0
        y: 44
        padding: 10
        enter: Transition {}
        exit: Transition {}
        property alias allowButton: aiApprovalBody.allowButton
        property alias denyButton: aiApprovalBody.denyButton
        background: Rectangle {
            radius: 4
            color: "#2d3a46"
            border.color: "#d0a040"
            border.width: 1
        }
        contentItem: AiApprovalContent { id: aiApprovalBody }
    }

    // The same prompt while an APPLICATION-MODAL dialog window (Settings,
    // Project Settings, Save As, ...) blocks input to this window: a small
    // frameless tool window, transient to that dialog (so the modality does
    // not block it), that does not accept focus. Shown only in that case.
    Window {
        id: aiApprovalWindow
        objectName: "aiApprovalWindow"
        transientParent: AiControl.blockingModalWindow
        flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowDoesNotAcceptFocus
        visible: AiControl.approvalPending && AiControl.blockingModalWindow !== null
        width: aiApprovalWindowBody.implicitWidth + 20
        height: aiApprovalWindowBody.implicitHeight + 20
        x: root.x + root.width - width - 16
        y: root.y + 44
        color: "#2d3a46"
        property alias allowButton: aiApprovalWindowBody.allowButton
        property alias denyButton: aiApprovalWindowBody.denyButton
        Rectangle {
            anchors.fill: parent
            color: "transparent"
            border.color: "#d0a040"
            border.width: 1
        }
        AiApprovalContent {
            id: aiApprovalWindowBody
            anchors.centerIn: parent
        }
    }

    // "Undo: <step>" / "Redo: <step>" at the top for a moment: the step taken back
    // may be another one than the user has in mind (a switch, not a value).
    Rectangle {
        id: historyNotice
        objectName: "historyNotice"
        property alias text: historyNoticeText.text
        visible: opacity > 0
        opacity: 0
        z: 10000
        anchors.top: parent.top
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.topMargin: 44
        width: historyNoticeText.width + 28
        height: historyNoticeText.implicitHeight + 14
        radius: 4
        color: "#2d3a46"
        border.color: "#4f7aa0"
        border.width: 1
        Behavior on opacity { NumberAnimation { duration: 150 } }
        Text {
            id: historyNoticeText
            anchors.centerIn: parent
            width: Math.min(implicitWidth, 520)
            elide: Text.ElideRight
            color: "#e6eef5"
            font.pixelSize: 13
        }
        Timer { id: historyNoticeTimer; interval: 3000; onTriggered: historyNotice.opacity = 0 }
        Connections {
            target: root.timelinePanelRef
            ignoreUnknownSignals: true
            function onHistoryStepped(text) {
                historyNotice.text = text
                historyNotice.opacity = 1
                historyNoticeTimer.restart()
            }
        }
    }

    // "AI client connected: <name>" - shown on the first connection of each
    // MCP client session to this window (AiControl, src/core/ai/). A plain
    // item, not a Popup: never modal, never takes focus or input.
    Rectangle {
        id: aiConnectedNotice
        objectName: "aiConnectedNotice"
        property string clientName: ""
        property string purpose: ""
        visible: opacity > 0
        opacity: 0
        z: 10000
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.topMargin: aiApprovalPrompt.visible ? 44 + aiApprovalPrompt.height + 8 : 44
        anchors.rightMargin: 16
        width: aiNoticeText.implicitWidth + 24
        height: aiNoticeText.implicitHeight + 14
        radius: 4
        color: "#2d3a46"
        border.color: "#4f7aa0"
        border.width: 1
        Behavior on opacity { NumberAnimation { duration: 200 } }

        Text {
            id: aiNoticeText
            anchors.centerIn: parent
            textFormat: Text.PlainText
            text: aiConnectedNotice.purpose !== "" ? aiConnectedNotice.clientName + " (AI): " + aiConnectedNotice.purpose
                                                   : "AI client connected: " + aiConnectedNotice.clientName
            color: "#e6eef5"
            font.pixelSize: 12
        }
        Timer {
            id: aiNoticeTimer
            interval: 5000
            onTriggered: aiConnectedNotice.opacity = 0
        }
        Connections {
            target: AiControl
            function onClientConnected(clientName) { show(clientName, "") }
            function onClientIntroduced(clientName, purpose) { show(clientName, purpose) }
            function show(clientName, purpose) {
                aiConnectedNotice.clientName = clientName
                aiConnectedNotice.purpose = purpose
                aiConnectedNotice.opacity = 1
                aiNoticeTimer.restart()
            }
        }
    }
}
