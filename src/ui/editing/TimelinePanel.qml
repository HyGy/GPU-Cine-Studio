import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import QtQml.Models
import VideoEditor 1.0
import "PushPlanner.js" as Planner
import "../colour/GradeKeys.js" as GradeKeys
import "../colour/GradeGraph.js" as GradeGraph
import "../components"

Rectangle {
    id: timelineContainer

    SplitView.minimumWidth: 400
    SplitView.fillWidth: true
    color: palette.window
    border.color: "#1d1d1d"
    border.width: 1

    // === PUBLIC PROPERTIES ===
    property var timelineEngine: null
    property var updateTimelineEngine: null
    property var formatTimecode: null
    // PRIMARY / last-clicked clip - drives the Effect Stack inspector,
    // split, delete, right-click context menu. Multi-select (below)
    // only widens which clips an effect-application/move targets; the
    // inspector deliberately keeps showing just one clip's stack, not
    // some N-clip union/intersection view.
    property string selectedClipId: ""
    // Full selection, primary included. Always REASSIGNED wholesale
    // (never mutated in place, e.g. never `.push()`) - QML's property
    // dependency tracking only notices whole-property writes, not
    // in-place array mutation, and several bindings elsewhere key off
    // this directly.
    property var selectedClipIds: []
    // Last plain- or Ctrl-clicked clip; a Shift+click range is always
    // computed from this clip to the one just clicked and does NOT
    // move it - so repeated Shift+clicks grow/shrink one live range
    // from the same origin instead of compounding.
    property string selectionAnchorClipId: ""
    property var workspace: null

    // Keeps the two in sync for every PRE-EXISTING direct
    // `selectedClipId = x` write elsewhere in this file (right-click,
    // split, undo-prune, etc.) without having to find and update each
    // call site - collapsing the wider selection down to just the new
    // primary is the correct behaviour for all of them. selectOnly()/
    // toggleSelection()/selectRange() above manage selectedClipIds
    // directly and this handler is a harmless no-op for their writes
    // (selectedClipId already matches by the time they assign it).
    onSelectedClipIdChanged: {
        if (selectedClipId !== "" && selectedClipIds.indexOf(selectedClipId) < 0)
            selectedClipIds = [selectedClipId]
    }

    property alias tracksModel: tracksModel
    // The scrolling tracks area (tests read contentX).
    property alias tracksFlickable: tracksContentFlickable
    property alias toolbar: timelineToolbar
    property alias splitBlockedDialog: splitBlockedWindow
    property alias clipsModel: clipsModel
    property alias clipContextMenu: clipContextMenu

    // === ZOOM PROPERTIES ===
    property real pixelsPerSecond: 50
    property real minPixelsPerSecond: 5
    property real maxPixelsPerSecond: 200
    // Master gain (linear). Preview-only: the engine's "audio-filter" bin
    // applies it; the render folds it into each clip's trackVolume.
    property real masterVolume: 1.0
    // True end of the last clip (start+duration, max across all clips) -
    // updated by rebuildClipIndex() on every edit, so it's always current
    // without a separate scan. totalSeconds derives from it below.
    property real contentEndSeconds: 0
    // Was a plain property, hardcoded to 120 and only ever written once,
    // on project load - a project built IN-SESSION (never saved/reloaded)
    // could never scroll or render past 120s no matter how long it
    // actually was (getTimelineDurationForRender() in main.qml silently
    // truncated renders there too - see its own fix). Now derived from
    // the actual content, with 60s of working headroom past the last
    // clip, floored at 120s so an empty/short project still has a
    // reasonable minimum ruler/scroll range.
    readonly property int totalSeconds: Math.max(120, Math.ceil(contentEndSeconds) + 60)

    // === DEV-ONLY: synthetic clip generator for Stage 3b scaling measurement ===
    // NEVER enabled in a shipped build. Flip devToolsEnabled to true by
    // hand when measuring, then use the Dev buttons in TimelineToolbar.
    // devGenerateClips() deliberately does NOT call updateTimelineEngine():
    // the point is to measure QML delegate/binding cost, and asking GES to
    // actually build hundreds of real clips would take a long time and
    // measure the wrong thing.
    property bool devToolsEnabled: false
    property real devLastRefilterMs: 0
    property int devCreateCount: 0
    property int devDestroyCount: 0

    function devGenerateClips(count) {
        // Reuse an existing clip's source so itemName/path look realistic.
        var proto = null
        for (var p = 0; p < clipsModel.count; p++) {
            var pc = clipsModel.get(p)
            if (pc.itemPath) { proto = pc; break }
        }
        var path = proto ? proto.itemPath : ""
        var name = proto ? proto.itemName : "synthetic"
        var srcId = proto ? proto.sourceItemId : ""
        var wf = proto ? proto.waveformPath : ""

        var t0 = Date.now()
        var dur = 3.0
        var gap = 0.5
        var vTracks = []
        for (var ti = 0; ti < tracksModel.count; ti++) {
            if (tracksModel.get(ti).type === "video") vTracks.push(tracksModel.get(ti).trackId)
        }
        if (vTracks.length === 0) return
        var cursor = {}
        for (var vi = 0; vi < vTracks.length; vi++) cursor[vTracks[vi]] = contentEndSeconds + 5

        for (var i = 0; i < count; i++) {
            var tid = vTracks[i % vTracks.length]
            var st = cursor[tid]
            cursor[tid] = st + dur + gap
            clipsModel.append({
                clipId: "syn_" + Date.now() + "_" + i,
                trackId: tid,
                itemName: name + " " + i,
                itemPath: path,
                startTime: st,
                durationSeconds: dur,
                hasVideo: true, hasAudio: false,
                sourceOffset: 0,
                hasTransition: false, transitionDuration: 0, transitionType: "",
                transitionOriginalBId: "", transitionOriginalStartB: 0,
                linkGroupId: "", linkedClipId: "", isLinked: false,
                sourceItemId: srcId, waveformPath: wf
            })
        }
        var tAppend = Date.now() - t0
        var t1 = Date.now()
        checkAllClipNeighbors()
        console.log("[dev] generated", count, "clips: append", tAppend, "ms, index+refilter",
                    (Date.now() - t1), "ms, total model count", clipsModel.count)
    }

    function devRemoveSyntheticClips() {
        for (var i = clipsModel.count - 1; i >= 0; i--) {
            if (clipsModel.get(i).clipId.indexOf("syn_") === 0) clipsModel.remove(i)
        }
        checkAllClipNeighbors()
        console.log("[dev] synthetic clips removed, model count", clipsModel.count)
    }

    function devReportDelegates() {
        console.log("[dev] model rows:", clipsModel.count,
                    "| created:", devCreateCount, "destroyed:", devDestroyCount,
                    "| live:", devCreateCount - devDestroyCount,
                    "| lastRefilter:", devLastRefilterMs.toFixed(2), "ms")
    }

    function devTimeZoom() {
        var t = Date.now()
        zoomIn()
        console.log("[dev] zoomIn step:", Date.now() - t, "ms")
    }

    // === STAGE 3b: WINDOWED (VIRTUALIZED) CLIP RENDERING ===
    // Clip and transition delegates are instantiated only for rows whose
    // time span intersects the visible viewport plus one viewport of
    // overscan on each side. Implemented with a QML DelegateModel per
    // Repeater, each carrying a non-default "win" group with
    // includeByDefault: false and filterOnGroup: "win" - so a row has a
    // delegate if and only if refilterWindow() has put it in "win".
    //
    // Deliberately NOT a C++ QSortFilterProxyModel: that would replace
    // clipsModel's identity for every existing consumer
    // (EditingWorkspace.updateTimelineEngine()/getProjectJSON(),
    // main.qml's render-duration helper, every findClipRow()) - that's
    // Stage 4/5 territory. A DelegateModel is purely a view-side adapter;
    // clipsModel and every model-based code path are untouched.
    //
    // windowFilterEnabled is the master switch. Stage 3b-1 keeps it
    // false, so refilterWindow() puts EVERY row in "win" - isolating
    // "does DelegateModel work at all" from "is the predicate right".
    property bool windowFilterEnabled: true
    property real windowMinSeconds: 0
    property real windowMaxSeconds: 0
    // The window that was last actually APPLIED to the groups - used by
    // scheduleRefilter() to decide whether the 40ms debounce is safe or
    // whether this scroll jumped clean out of the overscan and needs an
    // immediate pass.
    property real appliedWindowMinSeconds: -1e9
    property real appliedWindowMaxSeconds: 1e9
    // Row-aligned [{id, s, e}] - built in the same single pass as
    // clipIndexByTrack (rebuildClipIndex()), so the window predicate
    // never needs its own scan of clipsModel.
    property var clipSpanByRow: []
    // Re-entrancy guard: refilterWindow() can create/destroy delegates,
    // whose Component.onCompleted (updateOverlapAmount()) and
    // onDestruction (unregisterClipItem()) run synchronously. Nothing in
    // those paths calls back into refilterWindow() today, but a nested
    // pass would operate on half-applied group state.
    property bool refilterInProgress: false

    // While true, refilterWindow() may ADD rows to "win" but never
    // remove any. The clips model is only written on RELEASE, so during
    // a drag the dragged clip's own model position stays where it was at
    // press time - an edge-scroll drag (edgeScrollTimer, 16ms, unbounded)
    // walks the viewport away from it, and a removing refilter would
    // destroy the very delegate whose MouseArea holds the mouse grab.
    // Neither onReleased nor onCanceled fires then, leaving
    // activeDragItem pointing at a destroyed object and scrollDirection
    // stuck non-zero - an unreleasable drag with runaway auto-scroll.
    // Deriving this from state the code already maintains (rather than a
    // pinnedClipIds set with its own pin/unpin bookkeeping) means it
    // cannot leak: there is no decrement to forget. It also covers the
    // trim handles, which press their OWN MouseAreas and never reach
    // TimelineClip's body onPressed.
    property string trimActiveClipId: ""
    readonly property bool windowAdditiveOnly: activeDragItem !== null || trimActiveClipId !== ""
    // Deferred, never synchronous: onReleased clears activeDragItem on
    // its FIRST line but then calls rebindPosition() on itself ~150 lines
    // later - a synchronous refilter here would destroy clipItem from
    // inside its own handler. Debounced (not Now) so it also lands after
    // onReleased's own Qt.callLater(checkAllClipNeighbors).
    onWindowAdditiveOnlyChanged: if (!windowAdditiveOnly) Qt.callLater(scheduleRefilter)

    // Viewport -> window bounds in SECONDS, with one full viewport of
    // overscan on each side. Overscan is what makes the 40ms debounce in
    // scheduleRefilter() safe: a scroll smaller than one viewport can
    // always wait, because everything it will reveal is already
    // instantiated.
    function recomputeWindow() {
        var pps = pixelsPerSecond
        var vw = tracksContentFlickable.width
        if (pps <= 0 || vw <= 0) return
        var vx = tracksContentFlickable.contentX
        windowMinSeconds = (vx - vw) / pps
        windowMaxSeconds = (vx + 2 * vw) / pps
    }

    function windowWantsRow(sp) {
        if (!windowFilterEnabled) return true
        if (!sp) return true
        // Interval intersection. Model [s,e] is a safe superset of a
        // clip's drawn extent: calculateVisualX() only shifts a B-side
        // clip's left edge RIGHT (inward), and an ACTIVE transition
        // overlay spans [e - transDur, e], also inside. The only thing
        // that pokes outside is the INACTIVE "+" button slot
        // (TimelineTransition.qml: e*pps - 12, width 24), i.e. 12 pixels
        // past e - swamped by a whole viewport of overscan.
        return (sp.e >= windowMinSeconds) && (sp.s <= windowMaxSeconds)
    }

    // Absolute membership write for one contiguous run of rows. Both
    // DelegateModels are driven from the SAME desired-state array - a
    // transition delegate's drawn extent is inside its clip's span, so
    // there is no reason for them to have different windows, and keeping
    // them in lockstep means transitionItemsByOwner and clipItemsById
    // always have matching holes.
    //
    // setGroups() (as opposed to addGroups/removeGroups) writes ABSOLUTE
    // membership, which makes this pass stateless and idempotent: it is
    // correct no matter what the previous membership was, so it needs no
    // row-aligned cache that could desynchronize when clipsModel.remove()
    // shifts every later row's items-group index down by one (which it
    // does, in deleteSelectedClip()).
    function applyWinRun(from, count, wanted) {
        if (count <= 0) return
        var g = wanted ? ["items", "win"] : ["items"]
        clipDM.items.setGroups(from, count, g)
        transDM.items.setGroups(from, count, g)
    }

    function refilterWindow() {
        if (refilterInProgress) return

        var n = clipsModel.count
        var spans = clipSpanByRow
        if (!spans || spans.length !== n) {
            // Model changed without a rebuildClipIndex() in between -
            // the spans array is row-aligned, so a stale length means
            // stale indices. Rebuild rather than guess. Done BEFORE the
            // in-progress guard below is set: rebuildClipIndex() writes
            // contentEndSeconds -> totalSeconds -> contentWidth, which
            // can make the Flickable clamp contentX (StopAtBounds) and
            // synchronously trigger a nested refilterWindow() via
            // onContentXChanged/scheduleRefilter(). Letting that nested
            // call run to completion here - rather than toggling the
            // guard off/on around rebuildClipIndex(), which let it
            // observe a half-set guard state - is what actually
            // prevents a half-applied pass.
            rebuildClipIndex()
            n = clipsModel.count
            spans = clipSpanByRow
        }

        // clipsModel.count updates synchronously, but clipDM/transDM's
        // own group bookkeeping reacts to the model's insert/remove
        // signal on its own schedule - a bulk append (+500) can have
        // this pass observe n already caught up while the DelegateModels
        // haven't. setGroups() below would then index out of range
        // (Qt warning, no-op) and, worse, still let the non-additive
        // branch claim appliedWindow as fully applied even though
        // nothing was actually written for the new rows - leaving them
        // invisible until an unrelated scroll/zoom. Defer one tick
        // instead of guessing.
        if (clipDM.items.count !== n || transDM.items.count !== n) {
            windowRefilterTimer.restart()
            return
        }

        if (refilterInProgress) return
        refilterInProgress = true

        var t0 = devToolsEnabled ? Date.now() : 0

        var additiveOnly = windowAdditiveOnly
        var runStart = -1
        var runWanted = false

        for (var i = 0; i < n; i++) {
            var wanted = windowWantsRow(spans[i])
            if (runStart < 0) { runStart = i; runWanted = wanted; continue }
            if (wanted !== runWanted) {
                if (runWanted || !additiveOnly) applyWinRun(runStart, i - runStart, runWanted)
                runStart = i
                runWanted = wanted
            }
        }
        if (runStart >= 0 && (runWanted || !additiveOnly)) {
            applyWinRun(runStart, n - runStart, runWanted)
        }

        // A pass that was allowed to REMOVE can claim the window as
        // exactly applied. An additive-only pass can never claim removal
        // happened, but it DID just add every row this window wants - so
        // it's safe (and necessary for performance) to grow the applied
        // frontier to at least cover it, just never shrink it: without
        // this, appliedWindow* stays frozen at its pre-drag value for the
        // whole drag, so scheduleRefilter()'s bypass check re-fires on
        // literally every 16ms edgeScrollTimer tick (a full O(n) pass
        // each time, with the 40ms debounce never getting a chance to
        // coalesce anything) instead of settling back into the debounced
        // path after the first tick extends coverage.
        if (additiveOnly) {
            appliedWindowMinSeconds = Math.min(appliedWindowMinSeconds, windowMinSeconds)
            appliedWindowMaxSeconds = Math.max(appliedWindowMaxSeconds, windowMaxSeconds)
        } else {
            appliedWindowMinSeconds = windowMinSeconds
            appliedWindowMaxSeconds = windowMaxSeconds
        }

        if (devToolsEnabled) devLastRefilterMs = Date.now() - t0
        refilterInProgress = false
    }

    function refilterWindowNow() {
        windowRefilterTimer.stop()
        recomputeWindow()
        refilterWindow()
    }

    // Debounced entry point with a bypass. Normal scrolling coalesces
    // into one pass per 40ms; a jump that lands outside the currently
    // applied window (scrollbar drag, zoomToFit, a seek-driven jump)
    // cannot wait, because the rows it needs have no delegate at all -
    // waiting would show a blank timeline for a frame or four.
    function scheduleRefilter() {
        if (!windowFilterEnabled) { windowRefilterTimer.restart(); return }
        var pps = pixelsPerSecond
        var vw = tracksContentFlickable.width
        if (pps > 0 && vw > 0) {
            var vx = tracksContentFlickable.contentX
            var vLo = vx / pps
            var vHi = (vx + vw) / pps
            if (vLo < appliedWindowMinSeconds || vHi > appliedWindowMaxSeconds) {
                refilterWindowNow()
                return
            }
        }
        windowRefilterTimer.restart()
    }

    Timer {
        id: windowRefilterTimer
        interval: 40
        repeat: false
        onTriggered: timelineContainer.refilterWindowNow()
    }

    // Zoom changes seconds-per-pixel, so the window's bounds in SECONDS
    // change even at a fixed contentX. Goes through scheduleRefilter()
    // (not a direct refilterWindowNow()) so a genuine zoom-out that
    // escapes the applied window still gets an immediate pass (no
    // blank-frame risk - scheduleRefilter()'s bypass check recomputes
    // vLo/vHi from the CURRENT pixelsPerSecond), but a burst of rapid
    // wheel-driven zoom steps that keeps landing inside the already-
    // applied window coalesces into the normal 40ms debounce instead of
    // one full O(n) refilter pass - with its own batch of real
    // QQuickItem creation/destruction via the DelegateModel "win" group
    // - per wheel tick. Was an unconditional refilterWindowNow() until a
    // SIGSEGV (QV4::Object::insertMember/StoreElement, 2026-10-12) was
    // caught under gdb reproducing from rapid zoom in/out alone, no
    // scrolling - see TODO.txt. Not a confirmed root-cause fix, just a
    // reduction in how often that churn can happen back-to-back.
    onPixelsPerSecondChanged: scheduleRefilter()

    // === LAYOUT PROPERTIES ===
    // Row pitch of one track (row + 1 px spacing); clips sit 5 px below the
    // row top. Shift + wheel over the tracks changes it (remembered), Resolve
    // style: at the smallest the clip is twice its name row (blue body + name
    // only), at the largest the pictures are 112 px high (frame not counted).
    readonly property int clipBarH: 24
    readonly property int clipPicInset: 3
    readonly property int minTrackHeight: 2 * clipBarH + 11
    readonly property int maxTrackHeight: clipPicInset + 112 + 1 + clipBarH + 11
    property int trackHeight: {
        var h = Number(Backend.getSetting("timeline/trackHeight", 121))
        return Math.max(minTrackHeight, Math.min(maxTrackHeight, isNaN(h) ? 121 : Math.round(h)))
    }
    readonly property int clipHeight: trackHeight - 11
    function setTrackHeight(h) {
        var v = Math.max(minTrackHeight, Math.min(maxTrackHeight, Math.round(h)))
        if (v === trackHeight) return
        trackHeight = v
        trackGeometryRevision++
        Backend.setSetting("timeline/trackHeight", v)
    }

    // === EDITING PROPERTIES ===
    // App-wide setting (Settings > Editing); read live so a change in the
    // dialog applies to the next transition without a restart.
    function defaultTransitionDurationNow() {
        var v = parseFloat(Backend.getSetting("editing/defaultTransitionDuration", 2.0))
        return (isNaN(v) || v <= 0) ? 2.0 : v
    }
    property real defaultTransitionDuration: defaultTransitionDurationNow()
    function projectFps() {
        var parts = String(Backend.getSetting("project/fps", "30")).split("/")
        var f = parseFloat(parts[0]) / (parts.length > 1 ? parseFloat(parts[1]) : 1)
        return f > 0 ? f : 30
    }
    // Clip length as ss:ff / m:ss:ff / h:mm:ss:ff in the project's frame rate
    // (nominal rate for counting, so 29.97 counts 30 frames per second).
    function clipLengthText(sec) {
        var fps = projectFps()
        var nominal = Math.max(1, Math.round(fps))
        var frames = Math.max(0, Math.round(sec * fps))
        var ff = frames % nominal
        var s = Math.floor(frames / nominal)
        var p2 = function (n) { return (n < 10 ? "0" : "") + n }
        if (s >= 3600) return Math.floor(s / 3600) + ":" + p2(Math.floor(s / 60) % 60) + ":" + p2(s % 60) + ":" + p2(ff)
        if (s >= 60) return Math.floor(s / 60) + ":" + p2(s % 60) + ":" + p2(ff)
        return p2(s) + ":" + p2(ff)
    }
    property bool rippleEditEnabled: true
    property bool splitAllTracksMode: false  // false = csak kijelölt klip, true = minden track
    // Ripple on: close the gap on ALL unlocked tracks by the same amount
    // (music/narration stays aligned with the picture) instead of only the
    // edited track(s) + linked partners. Project state (EditingWorkspace
    // saves/loads it), default off; not part of undo.
    property bool rippleAllTracks: false

    // Has a clip with these `effects` (JSON text) an effect besides its colour
    // grade? For the fx mark here and on the Colour workspace.
    function hasListEffects(e) {
        if (e === "" || e === "[]") return false
        if (e.indexOf("\"grade\"") < 0) return true
        try {
            return JSON.parse(e).some(function(x) { return !x || x.type !== "grade" })
        } catch (err) { return true }
    }

    readonly property var effectLabels: ({
        colorbalance: "Color Balance", gamma: "Gamma", lut3d: "3D LUT", imageoverlay: "Image Overlay",
        colorkey: "Chroma Key", transform: "Position/Zoom", fade: "Fade", brightness: "Brightness",
        contrast: "Contrast", volume: "Volume", cleanvoice: "Clean Voice", curves: "Curves", grade: "Colour grade",
        blur: "Blur", mosaic: "Mosaic", sharpen: "Sharpen", glow: "Glow", vignette: "Vignette", grain: "Film Grain",
        crop: "Crop", flip: "Flip", rotate: "Rotate"
    })
    // The effects' names, one on a line, for the fx mark's tooltip.
    function effectNames(e) {
        try {
            return JSON.parse(e).filter(function(x) { return x && x.type !== "grade" })
                    .map(function(x) { return (effectLabels[x.type] || x.name || x.type) + (x.enabled === false ? " (off)" : "") }).join("\n")
        } catch (err) { return "" }
    }

    // The same for the G mark: what the nodes of the grade do.
    function gradeNames(e) {
        try {
            return GradeGraph.describe(JSON.parse(e).find(function(x) { return x && x.type === "grade" }), function(t) { return effectLabels[t] || t }) || "Colour grade"
        } catch (err) { return "Colour grade" }
    }

    // ... and a colour grade that is on? For the G mark at both places.
    function hasActiveGrade(e) {
        if (!e || e.indexOf("\"grade\"") < 0) return false
        try {
            return JSON.parse(e).some(function(x) {
                return x && x.type === "grade" && x.enabled !== false && x.nodes && x.nodes.length > 0
            })
        } catch (err) { return false }
    }

    // Selected transition (owner clip id = the outgoing clip A that owns it),
    // "" = none. Edited in EditingWorkspace's Transition tab. Either clips or a
    // transition are selected, never both.
    property string selectedTransitionId: ""
    function selectTransition(ownerClipId) {
        selectOnly("")
        selectedTransitionId = ownerClipId
    }
    function clearTransitionSelection() { selectedTransitionId = "" }
    onClipSelectionTouched: clearTransitionSelection()
    // Bumped on any clipsModel change; Transition tab bindings depend on it.
    property int transitionRevision: 0
    // clips on a track, for the track header's "N Clips" line. Counted once
    // after a batch of model changes: counting on every inserted row made
    // loading a timeline of n clips cost n * n.
    property var clipCountByTrack: ({})
    function trackClipCount(trackId) { return clipCountByTrack[trackId] || 0 }
    function updateClipCounts() {
        var by = {}
        for (var i = 0; i < clipsModel.count; i++) {
            var t = clipsModel.get(i).trackId
            by[t] = (by[t] || 0) + 1
        }
        clipCountByTrack = by
    }
    onTransitionRevisionChanged: Qt.callLater(updateClipCounts)
    Connections {
        target: clipsModel
        function onDataChanged() { timelineContainer.transitionRevision++ }
        function onRowsInserted() { timelineContainer.transitionRevision++ }
        function onRowsRemoved() { timelineContainer.transitionRevision++ }
        function onRowsMoved() { timelineContainer.transitionRevision++ }
        function onModelReset() { timelineContainer.transitionRevision++ }
    }
    // Everything the Transition tab shows for the transition owned by
    // ownerClipId, or null when there is none (removed, undone, clip gone).
    function transitionInfo(ownerClipId) {
        var ctx = transitionContext(ownerClipId)
        if (!ctx) return null
        var a = clipsModel.get(ctx.rowA)
        var b = clipsModel.get(ctx.rowB)
        return {
            trackId: a.trackId,
            isVideo: a.trackId.startsWith("V"),
            type: a.transitionType || "crossfade",
            border: a.transitionBorder || 0,
            invert: a.transitionInvert || false,
            duration: ctx.duration,
            range: transitionDurationRange(ownerClipId),
            clipAName: a.itemName || "?",
            clipBName: b.itemName || "?"
        }
    }

    // Shared right-click context menu for ALL clips, replacing one
    // QtQuick Controls Menu instance PER clip delegate (a Menu is a Popup
    // with its own content ListView and, on most platforms, a backing
    // window - by far the heaviest single child TimelineClip.qml had,
    // created for every clip whether or not the user ever right-clicks).
    property string menuClipId: ""
    Menu {
        id: clipContextMenu
        objectName: "clipContextMenu"
        width: 260
        function keyed(label, id) {
            var t = Backend.shortcuts.revision >= 0 ? Backend.shortcuts.displayText(id) : ""
            return t ? label + "\t" + t : label
        }
        readonly property bool editable: !timelineContainer.lockedClipIds.has(timelineContainer.menuClipId)
        MenuItem {
            objectName: "ctxCut"
            text: clipContextMenu.keyed("Cut", "cut")
            enabled: clipContextMenu.editable
            onTriggered: clipClipboard.run("cut")
        }
        MenuItem {
            objectName: "ctxCopy"
            text: clipContextMenu.keyed("Copy", "copy")
            onTriggered: clipClipboard.run("copy")
        }
        MenuItem {
            objectName: "ctxPaste"
            text: clipContextMenu.keyed("Paste", "paste")
            enabled: clipClipboard.json !== ""
            onTriggered: clipClipboard.run("paste")
        }
        MenuItem {
            objectName: "ctxPasteAttributes"
            text: clipContextMenu.keyed("Paste Attributes...", "paste_attributes")
            enabled: clipContextMenu.editable && clipClipboard.hasClips
            onTriggered: clipClipboard.run("paste_attributes")
        }
        MenuSeparator {}
        MenuItem {
            text: "Split"
            enabled: clipContextMenu.editable
            // Right-click already sets selectedClipId = menuClipId (see
            // TimelineClip.qml's body MouseArea onClicked for the
            // RightButton branch) - splitAtPlayhead() reads that, and
            // (same as the toolbar Split button) only acts if the
            // playhead actually falls within this clip's range.
            onTriggered: timelineContainer.splitAtPlayhead()
        }
        MenuItem {
            objectName: "menuClipSpeed"
            text: "Clip Speed..."
            enabled: clipContextMenu.editable && timelineContainer.speedClips(timelineContainer.menuClipId).length > 0
            onTriggered: clipSpeedDialog.present(timelineContainer.speedClips(timelineContainer.menuClipId))
        }
        MenuItem {
            text: "Unlink Audio/Video"
            enabled: clipContextMenu.editable && timelineContainer.isClipLinked(timelineContainer.menuClipId)
            onTriggered: timelineContainer.unlinkClips(timelineContainer.menuClipId)
        }
        MenuItem {
            text: "Delete"
            // Right-click already sets selectedClipId = menuClipId (see
            // TimelineClip.qml's body MouseArea onClicked for the
            // RightButton branch) - deleteSelectedClip() reads that.
            onTriggered: timelineContainer.deleteSelectedClip()
            enabled: clipContextMenu.editable
        }
        MenuSeparator {}
        MenuItem {
            objectName: "menuOpenNested"
            readonly property bool usable: timelineContainer.nestedRefOf(timelineContainer.menuClipId) !== ""
            text: "Open Timeline"
            visible: usable
            height: usable ? implicitHeight : 0
            onTriggered: timelineContainer.openNested(timelineContainer.menuClipId)
        }
        MenuItem {
            objectName: "menuLocateLink"
            readonly property string link: timelineContainer.workspace.timelineStore.missingLinkOf(
                                               timelineContainer.nestedRefOf(timelineContainer.menuClipId))
            text: "Locate Project..."
            visible: link !== ""
            height: visible ? implicitHeight : 0
            onTriggered: timelineContainer.workspace.locateLink(link)
        }
        MenuItem {
            objectName: "menuShowSource"
            text: "Select Source in Project Bin"
            enabled: timelineContainer.sourceItemOf(timelineContainer.menuClipId) !== ""
            onTriggered: timelineContainer.workspace.selectSource(timelineContainer.menuClipId)
        }
        MenuItem {
            objectName: "menuShowInLogging"
            text: "Select Source in Logging"
            enabled: timelineContainer.sourceItemOf(timelineContainer.menuClipId) !== ""
            onTriggered: timelineContainer.workspace.selectSourceInLogging(timelineContainer.menuClipId)
        }
        MenuItem {
            objectName: "menuShowVirtual"
            text: "Show in Virtual"
            onTriggered: timelineContainer.workspace.showClipInVirtual(timelineContainer.menuClipId)
        }
        MenuItem {
            objectName: "menuOpenSource"
            text: "Open Source in Clip Monitor"
            enabled: timelineContainer.sourceItemOf(timelineContainer.menuClipId) !== ""
            onTriggered: timelineContainer.workspace.openSourceOfClip(timelineContainer.menuClipId)
        }
        MenuItem {
            objectName: "menuTranscribe"
            text: "Transcribe in Logging"
            enabled: timelineContainer.workspace.filesOfClips([timelineContainer.menuClipId]).length > 0
            onTriggered: timelineContainer.workspace.transcribeClips(timelineContainer.menuClipId, timelineContainer.selectedClipIds)
        }
    }

    // The timeline a clip is made of, "" for any other clip.
    function nestedRefOf(clipId) {
        var row = clipId === "" ? -1 : findClipRowById(clipId)
        return row >= 0 && clipsModel.get(row).clipKind === "timeline" ? (clipsModel.get(row).timelineRef || "") : ""
    }
    // Opens it; the playhead, when it stands on the clip, on the same frame.
    function openNested(clipId) {
        var ref = nestedRefOf(clipId)
        if (ref === "") return
        var c = clipsModel.get(findClipRowById(clipId))
        var inside = timelineEngine.position / 1000 - c.startTime
        var at = inside >= 0 && inside < c.durationSeconds ? inside * (c.speed || 1) + (c.sourceOffset || 0) : -1
        Qt.callLater(workspace.openTimelineAt, ref, at)      // it ends the clip that was clicked
    }

    // The bin item of a clip's source file, "" for a title or an unknown one.
    function sourceItemOf(clipId) {
        var row = clipId === "" ? -1 : findClipRowById(clipId)
        if (row < 0) return ""
        var c = clipsModel.get(row), m = Backend.projectBinModel
        if (c.clipKind === "title" || c.clipKind === "timeline") return ""
        if (c.sourceItemId && m.indexFromItemId(c.sourceItemId).valid) return c.sourceItemId
        return m.itemIdForPath(c.itemPath || "")
    }

    // Select the clip, put the playhead on its start and scroll it into view.
    function revealClip(clipId) {
        var row = findClipRowById(clipId)
        if (row < 0) return
        var c = clipsModel.get(row)
        selectOnly(clipId)
        ensureTrackRowVisible(getTrackIndexFromId(c.trackId))
        showTime(c.startTime)
    }
    // The playhead there, scrolled into view.
    function showTime(seconds) {
        if (timelineEngine) timelineEngine.seek(Math.ceil(seconds * 1000 - 1e-6))
        var f = tracksContentFlickable
        var x = seconds * pixelsPerSecond
        if (x < f.contentX || x > f.contentX + f.width * 0.8)
            f.contentX = Math.max(0, x - f.width * 0.2)
    }

    // === DRAG STATE ===
    property var activeDragItem: null
    property int scrollDirection: 0
    property int scrollSpeed: 20
    property real mouseTimeSeconds: 0.0

    // === SIGNALS ===
    signal requestNeighborCheck()
    // A clip was (re)selected by the user or by an editing action, even if
    // selectedClipId kept its value - the Clip Information panel uses it to
    // switch back to describing the timeline clip.
    signal clipSelectionTouched()
    signal playheadTaken()      // with the mouse, on the ruler
    // Új signal hibaüzenetekhez
    signal showMessage(string msg)

    // === CLIP INDEX (O(1)/O(log n) szomszéd- és overlap-lekérdezésekhez) ===
    // A régi kód minden szerkesztésnél O(n) modell-scant futtatott MINDEN
    // klip/transition delegate-ben (pl. calculateOverlapAmount(),
    // clipTransitionZone(), checkForNeighbor()) - ez n klipnél O(n^2)
    // ListModel.get() hívás egyetlen szerkesztésnél, és drag közben is
    // (lásd TimelineClip.updateDragPosition() korábbi hasTransitionGroup
    // számítása). Ez az index EGYSZER, egy O(n log n) átmenet alatt
    // épül fel checkAllClipNeighbors()-ben, a delegate-ek pedig már csak
    // ebből olvasnak O(1)/O(log n) alatt.
    property var clipIndexByTrack: ({})      // trackId -> [{clipId,startTime,durationSeconds,hasTransition,transitionDuration,transitionCutOffset}], startTime szerint rendezve
    property var overlapByClipId: ({})       // clipId(B) -> bejövő overlap mértéke (geometriai - calculateOverlapAmount() eredeti szemantikája)
    property var incomingTransDurById: ({})  // clipId(B) -> bejövő transition hossz (ID-alapú, transitionOriginalBId linkeléssel - clipTransitionZone() eredeti szemantikája)
    // clipId(B) -> A oldal transitionCutOffset-je (hol van a TÉNYLEGES
    // vágáspont az overlap elejétől, nem a feltételezett felezőpont) -
    // lásd KdenliveImporter.cpp emitEditingJson()'s transitionCutOffset:
    // Kdenlive-ból importált aszimmetrikus mixcut esetén ez eltér
    // transitionDuration/2-től, TimelineClip.qml ezt olvassa a B klip
    // vizuális pozíciójának/szélességének kiszámításához.
    property var incomingCutOffsetById: ({})

    function rebuildClipIndex() {
        var byTrack = {}
        var incoming = {}
        var incomingCutOffset = {}
        var maxEnd = 0
        var spans = new Array(clipsModel.count)

        for (var i = 0; i < clipsModel.count; i++) {
            var c = clipsModel.get(i)
            if (!byTrack[c.trackId]) byTrack[c.trackId] = []
            byTrack[c.trackId].push({
                clipId: c.clipId,
                startTime: c.startTime,
                durationSeconds: c.durationSeconds,
                hasTransition: c.hasTransition,
                transitionDuration: c.transitionDuration,
                transitionCutOffset: c.transitionCutOffset
            })
            if (c.hasTransition && c.transitionOriginalBId) {
                incoming[c.transitionOriginalBId] = c.transitionDuration
                incomingCutOffset[c.transitionOriginalBId] = c.transitionDuration / 2.0
            }
            var end = c.startTime + c.durationSeconds
            if (end > maxEnd) maxEnd = end
            // Row-aligned span for the Stage-3b window predicate. Row
            // order here is clipsModel row order (insertion order), NOT
            // time order - that's fine, the predicate is a plain interval
            // test per row, not a search.
            spans[i] = { id: c.clipId, s: c.startTime, e: end }
        }
        contentEndSeconds = maxEnd
        clipSpanByRow = spans

        var overlap = {}
        for (var trackId in byTrack) {
            if (!byTrack.hasOwnProperty(trackId)) continue
            var arr = byTrack[trackId]
            arr.sort(function(a, b) { return a.startTime - b.startTime })
            for (var k = 0; k < arr.length; k++) {
                var a = arr[k]
                if (!a.hasTransition) continue
                var aEnd = a.startTime + a.durationSeconds
                // A régi calculateOverlapAmount() geometriai feltétele
                // (other.startTime < model.startTime && otherEnd >
                // model.startTime) ekvivalens azzal, hogy a sorban
                // KÖVETKEZŐ klip kezdete A vége elé esik.
                if (k + 1 < arr.length) {
                    var b = arr[k + 1]
                    if (b.startTime < aEnd) {
                        overlap[b.clipId] = a.transitionDuration
                    }
                }
            }
        }

        clipIndexByTrack = byTrack
        overlapByClipId = overlap
        incomingTransDurById = incoming
        incomingCutOffsetById = incomingCutOffset
    }

    // Shared O(log n + k) wall lookup via clipIndexByTrack, replacing the
    // O(n) per-call scans that used to live in TimelineClip.getTrackWalls()/
    // getTrackWallsExcludeGroup() and TimelineDropArea.findTrackWalls() -
    // all three now call this. excludeIds: clipIds to skip (the dragged
    // clip/its linked partner, or a whole transition group). Returns pixel
    // units, matching those functions' existing contract. k is bounded by
    // how many consecutive entries must be skipped (excluded, or - in a
    // non-overlapping track, which is the only state the rest of this app
    // ever produces outside the bounded transition-crossfade overlap -
    // essentially never more than a couple).
    function getTrackWallsIndexed(trackId, centerSeconds, excludeIds) {
        var arr = clipIndexByTrack[trackId]
        if (!arr || arr.length === 0) {
            return { l: 0, r: 99999999 }
        }

        function isExcluded(clipId) {
            if (!excludeIds) return false
            for (var e = 0; e < excludeIds.length; e++) {
                if (excludeIds[e] === clipId) return true
            }
            return false
        }

        var lo = 0, hi = arr.length
        while (lo < hi) {
            var mid = (lo + hi) >> 1
            if (arr[mid].startTime < centerSeconds) lo = mid + 1
            else hi = mid
        }

        var leftWall = 0
        for (var i = lo - 1; i >= 0; i--) {
            var o = arr[i]
            if (isExcluded(o.clipId)) continue
            var oCenter = o.startTime + o.durationSeconds / 2
            if (centerSeconds >= oCenter) {
                leftWall = o.startTime + o.durationSeconds
                break
            }
            // Else: this predecessor's own center is still ahead of
            // centerSeconds, so per the original (pre-index) semantics it
            // would bucket toward rightWall, not leftWall - keep scanning
            // further back for the true left bound rather than stopping
            // here. Only reachable with unusually large/overlapping clips;
            // kept for safety even though the rest of the app already
            // enforces non-overlap outside the bounded transition zone.
        }

        var rightWall = 99999999
        for (var j = lo; j < arr.length; j++) {
            var o2 = arr[j]
            if (isExcluded(o2.clipId)) continue
            var o2Center = o2.startTime + o2.durationSeconds / 2
            if (centerSeconds < o2Center) {
                rightWall = o2.startTime
                break
            }
        }

        return { l: leftWall * pixelsPerSecond, r: rightWall * pixelsPerSecond }
    }

    // Direct, authoritative interval-overlap check - independent safety
    // net for TimelineDropArea.qml's findValidDropPosition(). That
    // function picks a neighbor's "wall" via a CENTER-based bucket
    // (which side of a neighboring clip's own center the drop's own
    // center falls on) - for a dragged item much WIDER than the gap
    // it's being dropped into (a title's fixed default duration into a
    // short gap between two existing clips, confirmed by a real user
    // report), that bucketing can pick the wrong neighbor as the
    // reference wall, under-reporting how far away the true obstacle
    // is and letting the drop land overlapping it despite being
    // reported "valid". This function doesn't replace that logic (kept
    // for its drag-feel/snapping behavior) - it's a final correctness
    // check run on the ALREADY-CLAMPED result, so it can only turn a
    // wrongly-accepted drop into a rejected one, never the reverse.
    function hasOverlapInRange(trackId, startSeconds, endSeconds, excludeIds) {
        var arr = clipIndexByTrack[trackId]
        if (!arr) {
            return false
        }
        for (var i = 0; i < arr.length; i++) {
            var c = arr[i]
            if (excludeIds && excludeIds.indexOf(c.clipId) >= 0) continue
            if (c.startTime < endSeconds && (c.startTime + c.durationSeconds) > startSeconds) {
                return true
            }
        }
        return false
    }

    // === CLIP/TRANSITION DELEGATE REGISTRY ===
    // TimelineClip's findLinkedVisualItem()/findClipVisualItem()/
    // findTransitionOverlay() used to linearly scan contentContainer's
    // QML children (container.children) to find a delegate by clipId -
    // O(n) per lookup, called repeatedly while building a drag's
    // transition group. Delegates register themselves here instead.
    // clipId is NOT a stable key across a clip's lifetime (split()
    // reassigns it on the same ListModel row/delegate instance without
    // destroying it), so registration happens on every clipId change,
    // not just once at creation - see TimelineClip.qml's syncRegistration().
    // These two registries are ES6 Maps, NOT plain objects used as dictionaries:
    // Qt 6.4.2's QV4 engine segfaults in QV4::Object::insertMember when keys
    // are added to a plain object after earlier keys of it were removed with
    // `delete obj[key]` (reproduced with a standalone QML file, no app code;
    // here it hit after a few undo/split/restore cycles that tore the
    // delegates down and re-created them). A Map keeps its entries in its
    // own table, not in the object's member storage, so set()/delete() are safe.
    property var clipItemsById: new Map()          // clipId -> TimelineClip instance
    property var transitionItemsByOwner: new Map() // ownerClipId -> TimelineTransition instance

    function registerClipItem(clipId, item) {
        if (clipId) clipItemsById.set(clipId, item)
    }
    function unregisterClipItem(clipId, item) {
        if (clipId && clipItemsById.get(clipId) === item) clipItemsById.delete(clipId)
    }
    function registerTransitionItem(ownerClipId, item) {
        if (ownerClipId) transitionItemsByOwner.set(ownerClipId, item)
    }
    function unregisterTransitionItem(ownerClipId, item) {
        if (ownerClipId && transitionItemsByOwner.get(ownerClipId) === item) transitionItemsByOwner.delete(ownerClipId)
    }

    // === TIMERS ===
    Timer {
        interval: 500
        running: true
        repeat: false
        onTriggered: timelineContainer.checkAllClipNeighbors()
    }

    Timer {
        id: edgeScrollTimer
        interval: 16
        running: scrollDirection !== 0
        repeat: true
        onTriggered: {
            var currentX = tracksContentFlickable.contentX
            var nextX = currentX + (scrollDirection * scrollSpeed)
            var maxScroll = tracksContentFlickable.contentWidth - tracksContentFlickable.width
            nextX = Math.max(0, Math.min(nextX, maxScroll))

            if (currentX !== nextX) {
                tracksContentFlickable.contentX = nextX
                // The additive-only hold (windowAdditiveOnly) is what
                // actually prevents the dragged clip from being evicted
                // mid-drag; this guard is the cheap second line of
                // defence - a destroyed QObject reads as falsy in QML, so
                // without it a stale activeDragItem would mean a
                // TypeError every 16ms forever plus runaway auto-scroll.
                if (activeDragItem && activeDragItem.updateDragPosition) activeDragItem.updateDragPosition()
            }
        }
    }

    // === TRANSITION LOGIC (ÚJ) ===

    // Felépíti a transition csoportot - visszaadja az összes clipId-t ami transition-ban van a megadott klippel
    function buildTransitionGroup(startClipId) {
        var group = []
        var visited = {}
        var toProcess = [startClipId]

        while (toProcess.length > 0) {
            var currentId = toProcess.shift()

            // Ha már feldolgoztuk, skip
            if (visited[currentId]) continue
            visited[currentId] = true

            // Megkeressük a klipet
            var currentClip = null
            for (var i = 0; i < clipsModel.count; i++) {
                var c = clipsModel.get(i)
                if (c.clipId === currentId) {
                    currentClip = c
                    break
                }
            }

            if (!currentClip) continue

            // Hozzáadjuk a csoporthoz
            group.push(currentId)

            // Ha a current klipnek van linked párja, azt is hozzáadjuk
            if (currentClip.isLinked && currentClip.linkedClipId && !visited[currentClip.linkedClipId]) {
                toProcess.push(currentClip.linkedClipId)
            }

            // ELŐRE: Ha van transition, akkor B klipet is hozzáadjuk (és annak linked párját)
            if (currentClip.hasTransition && currentClip.transitionOriginalBId && !visited[currentClip.transitionOriginalBId]) {
                toProcess.push(currentClip.transitionOriginalBId)

                // Ha a B klipnek van linked párja, azt is hozzáadjuk
                for (var k = 0; k < clipsModel.count; k++) {
                    var bClip = clipsModel.get(k)
                    if (bClip.clipId === currentClip.transitionOriginalBId) {
                        if (bClip.isLinked && bClip.linkedClipId && !visited[bClip.linkedClipId]) {
                            toProcess.push(bClip.linkedClipId)
                        }
                        break
                    }
                }
            }

            // HÁTRA: Keressük meg, hogy van-e olyan klip ami transition-ban van ezzel (A klip)
            for (var j = 0; j < clipsModel.count; j++) {
                var other = clipsModel.get(j)
                if (other.hasTransition && other.transitionOriginalBId === currentId && !visited[other.clipId]) {
                    toProcess.push(other.clipId)

                    // Ha az A klipnek van linked párja, azt is hozzáadjuk
                    if (other.isLinked && other.linkedClipId && !visited[other.linkedClipId]) {
                        toProcess.push(other.linkedClipId)
                    }
                }
            }
        }

        return group
    }

    // Transition típusok konfigurációja
    readonly property var videoTransitions: [
        "dissolve",         // Crossfade/dissolve (default)
        "bar-wipe-lr",     // Bar wipe left to right
        "bar-wipe-tb",     // Bar wipe top to bottom
        "box-wipe-tl",     // Box wipe from top-left
        "box-wipe-tr",     // Box wipe from top-right
        "box-wipe-br",     // Box wipe from bottom-right
        "box-wipe-bl",     // Box wipe from bottom-left
        "four-box-wipe-ci", // Four box clockwise in
        "four-box-wipe-co", // Four box clockwise out
        "barndoor-v",      // Vertical barndoor
        "barndoor-h",      // Horizontal barndoor
        "misc-diagonal-tl", // Diagonal from top-left
        "misc-diagonal-tr", // Diagonal from top-right
        "clock-cw12",      // Clock wipe from 12 o'clock
        "clock-cw3",       // Clock wipe from 3 o'clock
        "clock-cw6",       // Clock wipe from 6 o'clock
        "clock-cw9"        // Clock wipe from 9 o'clock
    ]

    readonly property var audioTransitions: [
        "crossfade"        // Audio crossfade (default)
    ]

    // Default párosítás (fix, beégetve)
    readonly property string defaultVideoTransition: "dissolve"
    readonly property string defaultAudioTransition: "crossfade"

    // Id-alapú belépési pontok a TimelineTransition delegate "+"/"×"
    // gombjaihoz. A delegate korábban a saját `index`-ét adta át
    // applyTransition()/removeTransition()-nek - ez a clipsModel-beli SOR
    // indexe csak addig, amíg a delegate-ek 1:1-ben megfelelnek a modell
    // soroknak. Egy jövőbeli szűrt/virtualizált nézet alatt (Stage 3b)
    // `index` a SZŰRT csoporton belüli pozíció lenne, nem a forrás-sor -
    // ez a "+"/"×" gombot egy TETSZŐLEGES ROSSZ klipre alkalmazná/törölné.
    // Id-vel azonosítva ez a hiba strukturálisan kizárt.
    // o (optional, the AI tools): what is not the default - duration, type, border, invert.
    function applyTransitionById(clipId, o) {
        var row = findClipRowById(clipId)
        if (row >= 0) applyTransition(row, o)
    }
    function removeTransitionById(clipId) {
        var row = findClipRowById(clipId)
        if (row >= 0) removeTransition(row)
    }
    // Changes an EXISTING transition's wipe shape in place (duration/cut
    // point untouched) - distinct from applyTransition()'s "create a new
    // transition" and removeTransition()'s "delete it". Video-only by
    // design: GES wipe types other than crossfade have no meaning on an
    // audio-only transition clip (see GesTransitions::applyTransitionTypes()'s
    // GES_TRACK_TYPE_VIDEO guard) - TimelineTransition.qml's picker is
    // only shown on video tracks in the first place, but this function
    // stays defensive rather than trusting the caller.
    function setTransitionTypeById(clipId, type) {
        var row = findClipRowById(clipId)
        if (row < 0) return
        var cd = clipsModel.get(row)
        if (!cd.hasTransition || !cd.trackId.startsWith("V")) return
        if (refuseLockedClip(clipId)) return
        beginUndoableEdit()
        clipsModel.setProperty(row, "transitionType", type)
        if (updateTimelineEngine) updateTimelineEngine()
        Backend.logOperation("transition_type_change", { clipId: clipId, trackId: cd.trackId, type: type })
        commitUndoableEdit("Change transition type")
    }
    // Wipe softness (GES "border", 0 = hard edge) and direction (GES
    // "invert") of an EXISTING transition. Both go through the engine's live
    // path (a property write on the live transition element, no timeline
    // rebuild). The linked audio row's transition (a crossfade) has no
    // such parameters, so only the video row is touched.
    function setTransitionParamsById(clipId, border, invert) {
        var row = findClipRowById(clipId)
        if (row < 0) return
        var cd = clipsModel.get(row)
        if (!cd.hasTransition || !cd.trackId.startsWith("V")) return
        if (refuseLockedClip(clipId)) return
        var b = Math.max(0, Math.min(65536, Math.round(border)))
        if ((cd.transitionBorder || 0) === b && (cd.transitionInvert || false) === invert) return
        beginUndoableEdit()
        clipsModel.setProperty(row, "transitionBorder", b)
        clipsModel.setProperty(row, "transitionInvert", invert)
        if (updateTimelineEngine) updateTimelineEngine()
        Backend.logOperation("transition_params_change", { clipId: clipId, trackId: cd.trackId, border: b, invert: invert })
        commitUndoableEdit("Change transition softness/direction")
    }
    // Shared by TimelineTransition.qml's type picker and (for the
    // common ones) its own label text - the full set this app can
    // actually realize, via GesTransitions::applyTransitionTypes()'s
    // "vtype" property write (TimelineEngine.cpp/RenderEngine.cpp), plus
    // the mapping table a Kdenlive luma-wipe import resolves onto
    // (KdenliveImporter.cpp's kLumaMappings). "crossfade" (labelled
    // Dissolve) is always first - it's GES's own default/no-wipe type.
    readonly property var availableTransitionTypes: [
        { nick: "crossfade", label: "Dissolve" },
        { nick: "bar-wipe-lr", label: "Bar Wipe (H)" },
        { nick: "bar-wipe-tb", label: "Bar Wipe (V)" },
        { nick: "box-wipe-br", label: "Box Wipe (BR)" },
        { nick: "box-wipe-bl", label: "Box Wipe (BL)" },
        { nick: "box-wipe-rc", label: "Box Wipe (Center)" },
        { nick: "iris-rect", label: "Iris Wipe" },
        { nick: "four-box-wipe-ci", label: "Double Iris" },
        { nick: "barndoor-v", label: "Barn Door (H)" },
        { nick: "barndoor-h", label: "Barn Door (V)" },
        { nick: "barndoor-dbl", label: "Barn Door (Diag \\)" },
        { nick: "barndoor-dtl", label: "Barn Door (Diag /)" },
        { nick: "diagonal-tl", label: "Diagonal Wipe (TL)" },
        { nick: "diagonal-tr", label: "Diagonal Wipe (TR)" },
        { nick: "barnvee-u", label: "Barn Vee" },
        { nick: "clock-cw12", label: "Clock Wipe" }
    ]
    function findClipRowById(clipId) {
        for (var i = 0; i < clipsModel.count; i++) {
            if (clipsModel.get(i).clipId === clipId) return i
        }
        return -1
    }

    // Resolves a clip row's linked AUDIO row, or -1.
    // A clip dropped on a video track is always split into a video row
    // (hasVideo:true/hasAudio:false) plus a SEPARATE linked audio row
    // (hasVideo:false/hasAudio:true) - see TimelineDropArea.qml. So a
    // row's own hasAudio flag says nothing about whether that clip has
    // audio in the project; the only authoritative test is whether its
    // linkedClipId resolves to a real audio row.
    function linkedAudioRowOf(c) {
        if (!c || !c.isLinked || !c.linkedClipId) return -1
        var r = findClipRowById(c.linkedClipId)
        if (r < 0) return -1
        return clipsModel.get(r).hasAudio === true ? r : -1
    }

    // === TRANSITIONS (the right clip slides over the left one) ===
    // A transition is an overlap of A (left) and B (right): A's last d and B's
    // first d seconds. Adding one moves B to the left by d, removing it moves B
    // back, a new duration by the difference. The in and out points of the
    // clips never change (user decision 2026-12-24). Drawn, the two meet in its middle. What is behind B follows
    // by the Ripple setting (off: it stays, one track, or all tracks), see
    // PushPlanner.slide(). transitionCutOffset: the middle of the overlap; a
    // Kdenlive import may have another one (KdenliveImporter.cpp), which only
    // the OTIO export uses.
    function sourceLengthOf(c) {
        if ((c.clipKind || "") === "title") return Infinity
        if (c.clipKind === "timeline") return c.nestedLength > 0 ? c.nestedLength : -1
        var L = timelineEngine ? timelineEngine.sourceDurationSeconds(c.itemPath || "") : -1
        if (L === Infinity || L > 0) return L
        if (c.sourceItemId) {
            var md = Backend.projectBinModel.getItemMetadata(c.sourceItemId)
            var s = md && md.duration ? durationToSeconds(md.duration) : 0
            if (s > 0) return s
        }
        return -1
    }
    // The sound (or picture) that goes with B: {rowA, rowB} of its own join on
    // its track - for an existing transition the one that is there, for a new one
    // the clip that ends where B's partner starts. null = none.
    function partnerPair(b, existing) {
        if (!b.isLinked || !b.linkedClipId) return null
        var rowB = findClipRowById(b.linkedClipId)
        if (rowB < 0) return null
        var bl = clipsModel.get(rowB)
        for (var i = 0; i < clipsModel.count; i++) {
            var c = clipsModel.get(i)
            if (c.trackId !== bl.trackId || c.clipId === bl.clipId) continue
            if (existing ? (c.hasTransition && c.transitionOriginalBId === bl.clipId)
                         : (!c.hasTransition && Math.abs(c.startTime + c.durationSeconds - bl.startTime) < 0.5 / projectFps()))
                return { rowA: i, rowB: rowB }
        }
        return null
    }
    // How long a transition between the two can be: each keeps a frame of its
    // own beside its other transition (GES cannot overlap three clips).
    function longestTransition(a, b) {
        var inA = 0
        for (var i = 0; i < clipsModel.count; i++) {
            var o = clipsModel.get(i)
            if (o.hasTransition && o.transitionOriginalBId === a.clipId) inA = o.transitionDuration || 0
        }
        var outB = b.hasTransition ? (b.transitionDuration || 0) : 0
        return Math.min(a.durationSeconds - inA, b.durationSeconds - outB) - 1.0 / projectFps()
    }
    // B (with the partner's B) moves by delta; false (and a notice) = not possible.
    function slideRightClip(pairs, delta, what) {
        var locked = tracksArray().filter(function(t) { return t.locked }).map(function(t) { return t.trackId })
        var ids = pairs.map(function(p) { return { a: clipsModel.get(p.rowA).clipId, b: clipsModel.get(p.rowB).clipId } })
        var plan = Planner.slide(clipsArray(), ids, delta, !rippleEditEnabled ? "off" : rippleAllTracks ? "all" : "track", locked)
        if (!plan.ok) {
            showTimelineNotice("Cannot " + what + ": " + plan.reason + "."
                               + (delta > 0 && !rippleEditEnabled ? " Turn on Ripple to move what is behind." : ""))
            return false
        }
        clipClipboard.applyShifts(plan)
        return true
    }
    // Written on the left clip.
    function writeTransition(pair, d, cut) {
        var a = clipsModel.get(pair.rowA)
        clipsModel.setProperty(pair.rowA, "transitionOriginalBId", clipsModel.get(pair.rowB).clipId)
        clipsModel.setProperty(pair.rowA, "transitionOriginalStartB", a.startTime + a.durationSeconds - d + cut)
        clipsModel.setProperty(pair.rowA, "transitionDuration", d)
        clipsModel.setProperty(pair.rowA, "transitionCutOffset", cut)
        clipsModel.setProperty(pair.rowA, "transitionAudioTrimA", 0)
        clipsModel.setProperty(pair.rowA, "hasTransition", true)
    }
    // Only the mark goes, nothing moves. The duration stays on the row: adding
    // the transition again gives it back.
    function clearTransitionMark(row) {
        clipsModel.setProperty(row, "transitionAudioTrimA", 0)
        clipsModel.setProperty(row, "hasTransition", false)
        clipsModel.setProperty(row, "transitionType", "")
    }
    function snapDownToFrame(t) {
        var fps = projectFps()
        return Math.floor(t * fps + 1e-6) / fps
    }

    // Short non-modal message at the bottom of the timeline (transition
    // shortened / refused, all-tracks ripple blocked). lastNotice is also
    // read by the automation tests.
    property string lastNotice: ""
    function showTimelineNotice(msg) {
        console.log("Timeline notice:", msg)
        lastNotice = msg
        timelineNotice.text = msg
        timelineNotice.opacity = 1
        timelineNoticeTimer.restart()
    }

    // Ellenőrzi és alkalmazza az átmenetet
    function applyTransition(clipIndex, o) {
        o = o || {}
        var clipA = clipsModel.get(clipIndex)
        if (clipA.hasTransition) return
        if (refuseLockedClip(clipA.clipId)) return
        var tolerance = 0.1

        // Track típus meghatározása (video vagy audio)
        var isVideoTrack = clipA.trackId.startsWith("V")
        var currentTransitionType = isVideoTrack ? defaultVideoTransition : defaultAudioTransition
        var linkedTransitionType = isVideoTrack ? defaultAudioTransition : defaultVideoTransition
        if (o.type) currentTransitionType = o.type

        // 1. Szomszéd keresése (Clip B)
        var clipBIndex = -1
        var clipB = null
        var endTimeA = clipA.startTime + clipA.durationSeconds
        for (var i = 0; i < clipsModel.count; i++) {
            var other = clipsModel.get(i)
            if (other.trackId === clipA.trackId && Math.abs(other.startTime - endTimeA) < tolerance && other.clipId !== clipA.clipId) {
                clipB = other
                clipBIndex = i
                break
            }
        }
        if (clipBIndex === -1 || !clipB) {
            console.log("Nem található szomszédos klip az átmenethez.")
            return
        }
        if (refuseLockedClip(clipB.clipId)) return

        // 2. Duration: the default, or what this pair had before it was removed.
        var d0 = defaultTransitionDurationNow()
        if (clipA.transitionOriginalBId === clipB.clipId && clipA.transitionDuration > 0) d0 = clipA.transitionDuration
        if (o.duration > 0) d0 = o.duration
        var pairs = [{ rowA: clipIndex, rowB: clipBIndex }]
        var maxD = longestTransition(clipA, clipB)
        var partner = partnerPair(clipB, false)
        if (partner) {
            pairs.push(partner)
            maxD = Math.min(maxD, longestTransition(clipsModel.get(partner.rowA), clipsModel.get(partner.rowB)))
        }
        var frame = 1.0 / projectFps()
        if (maxD < frame - 1e-9) {
            showTimelineNotice("Cannot add transition: the clips are too short for it.")
            return
        }
        var d = d0 > maxD + 1e-9 ? Math.max(frame, snapDownToFrame(maxD)) : d0

        // 3. B slides over A's end, by the ripple setting what is behind it too.
        beginUndoableEdit()
        if (!slideRightClip(pairs, endTimeA - d - clipB.startTime, "add transition")) {
            abortUndoableEdit()
            return
        }
        for (var p = 0; p < pairs.length; p++) {
            clipsModel.setProperty(pairs[p].rowA, "transitionType", p === 0 ? currentTransitionType : linkedTransitionType)
            // (the partner's join may have been off by a part of a frame)
            var al = clipsModel.get(pairs[p].rowA)
            var own = p === 0 ? d : al.startTime + al.durationSeconds - clipsModel.get(pairs[p].rowB).startTime
            writeTransition(pairs[p], own, own / 2.0)
        }
        if (o.border !== undefined) clipsModel.setProperty(clipIndex, "transitionBorder", o.border)
        if (o.invert !== undefined) clipsModel.setProperty(clipIndex, "transitionInvert", o.invert)
        if (d < d0 - 1e-9) showTimelineNotice("Transition shortened to " + d.toFixed(2) + " s (the clips are too short for more).")

        if (updateTimelineEngine) updateTimelineEngine()
        checkAllClipNeighbors()
        Backend.logOperation("transition_apply", {
            clipA: clipA.clipId, trackA: clipA.trackId,
            clipB: clipB.clipId, trackB: clipB.trackId,
            duration: d, cutOffset: d / 2.0, cutPoint: endTimeA - d / 2.0, linked: partner !== null
        })
        commitUndoableEdit("Apply transition")
    }

    function removeTransition(clipIndex) {
        var clipA = clipsModel.get(clipIndex)
        if (!clipA.hasTransition) return
        if (refuseLockedClip(clipA.clipId) || refuseLockedClip(clipA.transitionOriginalBId)) return
        beginUndoableEdit()
        var originalBId = clipA.transitionOriginalBId
        var d = clipA.transitionDuration || 0
        var clipBIndex = findClipRowById(originalBId)
        if (clipBIndex !== -1 && d > 0) {
            var pairs = [{ rowA: clipIndex, rowB: clipBIndex }]
            var partner = partnerPair(clipsModel.get(clipBIndex), true)
            if (partner) pairs.push(partner)
            // B goes back behind A's end
            if (!slideRightClip(pairs, clipA.startTime + clipA.durationSeconds - clipsModel.get(clipBIndex).startTime, "remove transition")) {
                abortUndoableEdit()
                return
            }
            if (partner) {
                // a longer one on the other track keeps what is left of it
                var al = clipsModel.get(partner.rowA)
                var rest = al.startTime + al.durationSeconds - clipsModel.get(partner.rowB).startTime
                if (rest > 0.5 / projectFps()) writeTransition(partner, rest, rest / 2.0)
                else clearTransitionMark(partner.rowA)
            }
        }
        clearTransitionMark(clipIndex)

        if (updateTimelineEngine) updateTimelineEngine()
        checkAllClipNeighbors()
        Backend.logOperation("transition_remove", {
            clipA: clipA.clipId, trackA: clipA.trackId, originalBId: originalBId
        })
        commitUndoableEdit("Remove transition")
    }

    // --- Transition duration change -----------------------------------
    // What setTransitionDurationById() and the drag UI need for the transition
    // owned by A: rows of A and B, the partner's transition, the longest duration.
    function transitionContext(ownerClipId) {
        var rowA = findClipRowById(ownerClipId)
        if (rowA < 0) return null
        var a = clipsModel.get(rowA)
        if (!a.hasTransition || !(a.transitionDuration > 0)) return null
        var rowB = findClipRowById(a.transitionOriginalBId)
        if (rowB < 0) return null
        var b = clipsModel.get(rowB)
        var d = a.transitionDuration
        var ctx = { rowA: rowA, rowB: rowB, duration: d, partner: partnerPair(b, true) }
        ctx.maxDuration = longestTransition(a, b)
        if (ctx.partner)
            ctx.maxDuration = Math.min(ctx.maxDuration, longestTransition(clipsModel.get(ctx.partner.rowA), clipsModel.get(ctx.partner.rowB)))
        ctx.maxDuration = Math.max(0, ctx.maxDuration)
        return ctx
    }
    // Allowed [min, max] in seconds (min = one project frame, max rounded
    // down to a whole frame) for the UI; null when there is no transition.
    function transitionDurationRange(ownerClipId) {
        var ctx = transitionContext(ownerClipId)
        if (!ctx) return null
        var fps = projectFps()
        return { min: 1.0 / fps, max: Math.max(1.0 / fps, Math.floor(ctx.maxDuration * fps + 1e-6) / fps) }
    }
    function snapTransitionDuration(ownerClipId, d) {
        var r = transitionDurationRange(ownerClipId)
        if (!r) return d
        var fps = projectFps()
        var snapped = Math.round(d * fps) / fps
        return Math.max(r.min, Math.min(r.max, snapped))
    }

    // Changes an existing transition from d to d'. A stays, B slides by the
    // difference (what is behind it by the ripple setting). Returns true when
    // something changed. One undoable edit.
    function setTransitionDurationById(ownerClipId, newDuration) {
        var ctx = transitionContext(ownerClipId)
        if (!ctx) return false
        var d = ctx.duration
        var nd = snapTransitionDuration(ownerClipId, newDuration)
        if (!(nd > 0) || Math.abs(nd - d) < 1e-6) return false
        var a = clipsModel.get(ctx.rowA)
        var aId = a.clipId
        var bId = clipsModel.get(ctx.rowB).clipId
        if (refuseLockedClip(aId) || refuseLockedClip(bId)) return false
        var cut = nd / 2.0
        var pairs = [{ rowA: ctx.rowA, rowB: ctx.rowB }]
        if (ctx.partner) pairs.push(ctx.partner)

        beginUndoableEdit()
        if (!slideRightClip(pairs, d - nd, "change the transition")) {
            abortUndoableEdit()
            return false
        }
        for (var p = 0; p < pairs.length; p++) writeTransition(pairs[p], nd, cut)

        if (updateTimelineEngine) updateTimelineEngine()
        checkAllClipNeighbors()
        Backend.logOperation("transition_duration", {
            clipA: aId, clipB: bId, oldDuration: d, newDuration: nd, cutOffset: cut
        })
        commitUndoableEdit("Change transition duration")
        return true
    }

    // Several of { duration, type, border, invert } of an existing transition as
    // ONE undo step (the AI tools; the UI changes one at a time).
    function changeTransition(ownerClipId, o) {
        var row = findClipRowById(ownerClipId)
        if (row < 0 || !clipsModel.get(row).hasTransition || refuseLockedClip(ownerClipId)) return
        var c = clipsModel.get(row)
        var old = { type: c.transitionType || "", border: c.transitionBorder || 0, invert: c.transitionInvert || false }
        var now = { type: o.type !== undefined ? o.type : old.type, border: o.border !== undefined ? o.border : old.border,
                    invert: o.invert !== undefined ? o.invert : old.invert }
        function write(v) {
            clipsModel.setProperty(row, "transitionType", v.type)
            clipsModel.setProperty(row, "transitionBorder", v.border)
            clipsModel.setProperty(row, "transitionInvert", v.invert)
        }
        var looks = now.type !== old.type || now.border !== old.border || now.invert !== old.invert
        var d = o.duration > 0 ? snapTransitionDuration(ownerClipId, o.duration) : c.transitionDuration
        var slides = Math.abs(d - c.transitionDuration) > 1e-6
        if (looks || slides) {
            beginUndoableEdit()
            if (looks) write(now)
            if (slides && !setTransitionDurationById(ownerClipId, d)) {      // refused, with a notice
                if (looks) write(old)
                abortUndoableEdit()
                return
            }
            if (!slides && updateTimelineEngine) updateTimelineEngine()
            Backend.logOperation("transition_change", { clipId: ownerClipId, type: now.type, border: now.border, invert: now.invert, duration: d })
            commitUndoableEdit("Change transition")
        }
        if (o.duration > d + 0.5 / projectFps())
            showTimelineNotice("Transition shortened to " + d.toFixed(2) + " s (the clips are too short for more).")
    }

    // ... (Maradék kód változatlan: Utility functions, Clip functions, Zoom functions, Models, UI Layout) ...
    // === UTILITY FUNCTIONS ===
    function durationToSeconds(durationStr) {
        if (!durationStr || durationStr === "") return 5
        var parts = durationStr.split(":")
        if (parts.length < 3) return 5
        return (parseInt(parts[0])||0)*3600 + (parseInt(parts[1])||0)*60 + (parseFloat(parts[2])||0)
    }

    // === TRACK INDEX (O(1) track lookups, mirrors the Stage-1 clip index) ===
    // getTrackIndexFromId()/getTrackType()/getTrackYPosition() used to
    // linearly scan tracksModel on every call - called from inside the
    // drag hot loop (updateTransitionGroupPosition() alone calls
    // tracks.get()-based scans multiple times per mouse-move). tracksModel
    // only has a handful of rows today, but it's user-extensible (+Track),
    // and the scan cost was paid every frame regardless.
    property var trackIndexById: ({})   // trackId -> row index in tracksModel
    property var trackTypeById: ({})    // trackId -> "video"/"audio"
    // Bumped on every rebuild. TimelineClip.y/TimelineTransition.y read
    // this (see those files) purely to force their y binding to
    // re-evaluate when a track is added/removed/reordered - getTrackYPosition()
    // reads tracksModel via trackIndexById, which on its own does NOT
    // retrigger a QML binding that calls it (the same non-reactivity trap
    // already documented for clipTransitionZone()/ListModel.get()).
    property int trackGeometryRevision: 0

    function rebuildTrackIndex() {
        lockRevision++
        var idx = {}
        var types = {}
        for (var i = 0; i < tracksModel.count; i++) {
            var t = tracksModel.get(i)
            idx[t.trackId] = i
            types[t.trackId] = t.type
        }
        trackIndexById = idx
        trackTypeById = types
        trackGeometryRevision++
        // Deferred: bulk rewrites (load, undo of a track change) clear()
        // and re-append rows one by one; judge the finished model only.
        Qt.callLater(ensureActiveTrack)
    }

    Connections {
        target: tracksModel
        function onCountChanged() { timelineContainer.rebuildTrackIndex() }
    }

    // Belt-and-braces: every edit path already routes through
    // checkAllClipNeighbors(), but an append/remove that somehow doesn't
    // would otherwise leave the new row permanently invisible under
    // Stage 3b's window filter. Debounced, so a bulk append (e.g.
    // loadProjectJSON()'s clip loop) collapses to a single pass.
    Connections {
        target: clipsModel
        function onCountChanged() { timelineContainer.scheduleRefilter() }
    }

    Component.onCompleted: {
        rebuildTrackIndex()
        // With includeByDefault: false on the "win" group, nothing has a
        // delegate until the first refilter.
        refilterWindowNow()
    }

    // === TRACK FUNCTIONS ===
    function getTrackIndexFromY(localY) {
        return Math.floor(localY / trackHeight)
    }

    function getTrackIdFromIndex(idx) {
        if (idx >= 0 && idx < tracksModel.count) return tracksModel.get(idx).trackId
        return null
    }

    function getTrackIndexFromId(trackId) {
        var idx = trackIndexById[trackId]
        return (idx === undefined) ? -1 : idx
    }

    function getTrackIdFromY(localY) {
        return getTrackIdFromIndex(getTrackIndexFromY(localY))
    }

    function getTrackType(trackId) {
        var t = trackTypeById[trackId]
        return (t === undefined) ? null : t
    }

    function getTrackYPosition(trackId) {
        var idx = trackIndexById[trackId]
        return (idx === undefined) ? 0 : idx * trackHeight
    }

    // === CLIP FUNCTIONS ===
    function canPlaceClipAtTime(trackId, startTime, durationSeconds, excludeClipId) {
        var newEnd = startTime + durationSeconds
        for (var i = 0; i < clipsModel.count; i++) {
            var clip = clipsModel.get(i)
            if (excludeClipId && clip.clipId === excludeClipId) continue
            if (clip.trackId !== trackId) continue
            if ((startTime + 0.01) < (clip.startTime + clip.durationSeconds) && (newEnd - 0.01) > clip.startTime) return false
        }
        return true
    }

    function checkAllClipNeighbors() {
        rebuildClipIndex()
        // Deferred, NOT synchronous. This function is called from inside
        // live signal handlers - TimelineTransition's "+" and "x" button
        // onClicked (via applyTransitionById/removeTransitionById), and in
        // a loop from deleteSelectedClip() - and a synchronous refilter
        // could destroy the very delegate whose handler we are executing
        // inside (classic Qt self-destruction crash). Qt.callLater dedupes
        // identical function references, so deleteSelectedClip()'s
        // repeated removeTransition() calls collapse into one pass, and it
        // still runs before the next render, so a freshly dropped/split
        // clip appears without a visible delay.
        Qt.callLater(refilterWindowNow)
        requestNeighborCheck()
    }

    // === TRACK MAPPING FUNCTIONS ===
    function getCorrespondingAudioTrack(videoTrackId) {
        var trackNum = videoTrackId.replace("V", "")
        var audioTrackId = "A" + trackNum
        for (var i = 0; i < tracksModel.count; i++) {
            if (tracksModel.get(i).trackId === audioTrackId) return audioTrackId
        }
        for (var j = 0; j < tracksModel.count; j++) {
            if (tracksModel.get(j).type === "audio") return tracksModel.get(j).trackId
        }
        return null
    }

    // === LINK MANAGEMENT FUNCTIONS ===
    function linkClips(clipId1, clipId2) {
        if (refuseLockedClip(clipId1) || refuseLockedClip(clipId2)) return
        beginUndoableEdit()
        var linkGroupId = "link_" + Date.now()
        for (var i = 0; i < clipsModel.count; i++) {
            var clip = clipsModel.get(i)
            if (clip.clipId === clipId1) {
                clipsModel.setProperty(i, "linkGroupId", linkGroupId)
                clipsModel.setProperty(i, "linkedClipId", clipId2)
                clipsModel.setProperty(i, "isLinked", true)
            }
            if (clip.clipId === clipId2) {
                clipsModel.setProperty(i, "linkGroupId", linkGroupId)
                clipsModel.setProperty(i, "linkedClipId", clipId1)
                clipsModel.setProperty(i, "isLinked", true)
            }
        }
        commitUndoableEdit("Link clips")
    }

    function unlinkClips(clipId) {
        if (refuseLockedClip(clipId)) return
        beginUndoableEdit()
        var linkedId = null
        for (var i = 0; i < clipsModel.count; i++) {
            var clip = clipsModel.get(i)
            if (clip.clipId === clipId) {
                linkedId = clip.linkedClipId
                clipsModel.setProperty(i, "linkGroupId", "")
                clipsModel.setProperty(i, "linkedClipId", "")
                clipsModel.setProperty(i, "isLinked", false)
            }
        }
        if (linkedId) {
            for (var j = 0; j < clipsModel.count; j++) {
                if (clipsModel.get(j).clipId === linkedId) {
                    clipsModel.setProperty(j, "linkGroupId", "")
                    clipsModel.setProperty(j, "linkedClipId", "")
                    clipsModel.setProperty(j, "isLinked", false)
                    break
                }
            }
        }
        commitUndoableEdit("Unlink clips")
    }

    function getLinkedClipId(clipId) {
        for (var i = 0; i < clipsModel.count; i++) {
            var clip = clipsModel.get(i)
            if (clip.clipId === clipId && clip.isLinked) {
                return clip.linkedClipId
            }
        }
        return null
    }

    function isClipLinked(clipId) {
        for (var i = 0; i < clipsModel.count; i++) {
            if (clipsModel.get(i).clipId === clipId) {
                return clipsModel.get(i).isLinked === true
            }
        }
        return false
    }

    // === TRACK DELETION (linked A/V pairs) ===
    //
    // A track can only be deleted together with every track its clips are
    // linked to - transitively (V1-A1-V2 chains included) - so a track
    // deletion never splits a linked A/V pair. A link counts only when
    // isLinked is set, linkedClipId is non-empty, the partner row exists
    // and sits on a DIFFERENT track; dangling links are ignored here and
    // cleared by deleteTracks(). Returns trackIds in tracksModel row
    // order, including trackId itself; [] when the track doesn't exist.
    function linkedTrackClosure(trackId) {
        if (getTrackIndexFromId(trackId) < 0) return []
        var clipTrack = {}
        var i, c
        for (i = 0; i < clipsModel.count; i++) {
            c = clipsModel.get(i)
            clipTrack[c.clipId] = c.trackId
        }
        var adj = {}
        for (i = 0; i < clipsModel.count; i++) {
            c = clipsModel.get(i)
            if (c.isLinked !== true || !c.linkedClipId) continue
            var p = clipTrack[c.linkedClipId]
            if (p === undefined || p === c.trackId) continue
            if (!adj[c.trackId]) adj[c.trackId] = {}
            if (!adj[p]) adj[p] = {}
            adj[c.trackId][p] = true
            adj[p][c.trackId] = true
        }
        var seen = {}
        seen[trackId] = true
        var queue = [trackId]
        while (queue.length > 0) {
            var cur = queue.shift()
            var nbrs = adj[cur] || {}
            for (var n in nbrs) {
                if (!seen[n]) { seen[n] = true; queue.push(n) }
            }
        }
        var out = []
        for (var tid in seen) {
            if (trackIndexById[tid] !== undefined) out.push(tid)
        }
        out.sort(function(a, b) { return trackIndexById[a] - trackIndexById[b] })
        return out
    }

    // "V1", or "V1 (MyName)" when the track has a non-empty name.
    function trackDisplayLabel(trackId) {
        var idx = getTrackIndexFromId(trackId)
        if (idx < 0) return trackId
        var name = tracksModel.get(idx).name
        return (name && name !== "" && name !== trackId) ? trackId + " (" + name + ")" : trackId
    }

    // Same effect as clicking a track header (TimelineTrackHeader.qml):
    // selects the row the toolbar's "- Del" acts on and makes it active.
    function selectTrackRow(trackId) {
        var idx = getTrackIndexFromId(trackId)
        if (idx < 0) return
        tracksContentList.currentIndex = idx
        setActiveTrack(trackId)
    }

    // Adds a track as ONE undo step ("Add track"): typeStr "Video" (new
    // V<max+1> on top), "Audio" (new A<max+1> at the bottom) or "AV" (both).
    // name may be "". Returns the new trackIds ([] for an unknown type,
    // nothing changed). The toolbar's "+ Track" dialog and
    // EditCommands.addTrack() both land here.
    function addTrack(typeStr, name) {
        if (typeStr !== "Video" && typeStr !== "Audio" && typeStr !== "AV") return []
        var newName = name || ""
        var created = []
        beginUndoableEdit()

        if (typeStr === "Video" || typeStr === "AV") {
            // Find max video number
            var mv = 0
            for (var i = 0; i < tracksModel.count; i++) {
                if (tracksModel.get(i).type === "video") {
                    var vn = parseInt(tracksModel.get(i).trackId.substring(1))
                    if (!isNaN(vn) && vn > mv) mv = vn
                }
            }
            var videoId = "V" + (mv + 1)
            tracksModel.insert(0, {trackId: videoId, type: "video", name: newName, disabled: false, hidden: false, muted: false, volume: 1.0, solo: false, pan: 0.0, locked: false})
            created.push(videoId)
        }

        if (typeStr === "Audio" || typeStr === "AV") {
            // Find max audio number
            var ma = 0
            for (var j = 0; j < tracksModel.count; j++) {
                if (tracksModel.get(j).type === "audio") {
                    var an = parseInt(tracksModel.get(j).trackId.substring(1))
                    if (!isNaN(an) && an > ma) ma = an
                }
            }
            var audioId = "A" + (ma + 1)
            tracksModel.append({trackId: audioId, type: "audio", name: newName, disabled: false, hidden: false, muted: false, volume: 1.0, solo: false, pan: 0.0, locked: false})
            created.push(audioId)
        }

        Backend.logOperation("track_add", { type: typeStr, name: newName })
        commitUndoableEdit("Add track")
        return created
    }

    // Deletes the given tracks and all their clips as ONE undo step and
    // ONE engine rebuild. Survivors whose link partner was removed get
    // their link fields cleared (defensive - the closure should already
    // have taken every partner track). Deliberately does NOT go through
    // deleteClipsById() (ripple + transition removal) and does not stop
    // playback.
    function deleteTracks(trackIds, primaryTrackId) {
        var ids = []
        var idSet = {}
        for (var k = 0; k < trackIds.length; k++) {
            var tid = trackIds[k]
            if (getTrackIndexFromId(tid) >= 0 && !idSet[tid]) { ids.push(tid); idSet[tid] = true }
        }
        if (ids.length === 0) return false
        for (var lk = 0; lk < ids.length; lk++)
            if (refuseLockedTrack(ids[lk])) return false

        beginUndoableEdit()
        Backend.logOperation("track_delete", { trackId: primaryTrackId, trackIds: ids })

        // Clips first - a clip on an unknown trackId would otherwise
        // render stacked on the top track (y=0) and keep playing in GES.
        for (var i = clipsModel.count - 1; i >= 0; i--) {
            if (idSet[clipsModel.get(i).trackId]) clipsModel.remove(i)
        }

        var rows = []
        for (var r = 0; r < ids.length; r++) rows.push(getTrackIndexFromId(ids[r]))
        rows.sort(function(a, b) { return b - a })
        for (var ri = 0; ri < rows.length; ri++) tracksModel.remove(rows[ri])

        // Clear dangling links on survivors.
        var present = {}
        for (var j = 0; j < clipsModel.count; j++) present[clipsModel.get(j).clipId] = true
        for (var s = 0; s < clipsModel.count; s++) {
            var c = clipsModel.get(s)
            if (c.linkedClipId && !present[c.linkedClipId]) {
                clipsModel.setProperty(s, "isLinked", false)
                clipsModel.setProperty(s, "linkedClipId", "")
                clipsModel.setProperty(s, "linkGroupId", "")
            }
        }

        // The toolbar's currentTrackIndex is BOUND to this - never
        // assign it there, or "- Del" stops following header selection.
        tracksContentList.currentIndex = -1
        pruneStaleSelection()

        if (updateTimelineEngine) updateTimelineEngine()
        // Rebuilds the clip/transition/overlap index, which otherwise
        // still holds entries for the clips just removed.
        checkAllClipNeighbors()

        commitUndoableEdit(ids.length > 1 ? "Delete linked tracks " + ids.join(", ") : "Delete track")
        return true
    }

    function isClipSelected(clipId) {
        if (selectedClipId === clipId) return true
        var selectedLinkedId = getLinkedClipId(selectedClipId)
        return selectedLinkedId === clipId
    }

    // === MULTI-SELECT ===
    // selectedClipId stays "primary" throughout (drives the inspector);
    // these only manage the wider selectedClipIds set used for effect
    // application and multi-clip move.
    function isClipInSelection(clipId) {
        return selectedClipIds.indexOf(clipId) >= 0
    }

    function selectOnly(clipId) {
        selectedClipId = clipId
        selectedClipIds = clipId === "" ? [] : [clipId]
        selectionAnchorClipId = clipId
        if (clipId !== "") clipSelectionTouched()
    }

    function toggleSelection(clipId) {
        var ids = selectedClipIds.slice()
        var i = ids.indexOf(clipId)
        if (i >= 0) {
            ids.splice(i, 1)
            if (selectedClipId === clipId) selectedClipId = ids.length ? ids[ids.length - 1] : ""
        } else {
            ids.push(clipId)
            selectedClipId = clipId   // last-clicked becomes primary
        }
        selectedClipIds = ids
        selectionAnchorClipId = clipId
        if (selectedClipId !== "") clipSelectionTouched()
    }

    // Shift+click: rectangular region from selectionAnchorClipId to
    // clipId - time span [min(start), max(end)] of both clips, across
    // every track whose tracksModel row index lies between the two
    // clips' track rows (inclusive). Degenerates to "everything between
    // them on this track" when both are on the same track, which is
    // what makes it feel predictable rather than arbitrary - picking
    // only the two clips' own tracks (ignoring ones visually between
    // them) would leave users wondering why an obviously-between clip
    // on a middle track was skipped.
    //
    // additive=true (Ctrl+Shift+click) unions the range into the
    // current selection; otherwise the range REPLACES it outright -
    // repeated Shift+clicks grow/shrink one range from the same
    // anchor instead of accreting clips from earlier, unrelated
    // Shift-clicks.
    function selectRange(clipId, additive) {
        var tRow = findClipRowById(clipId)
        if (tRow < 0) return
        var aRow = selectionAnchorClipId ? findClipRowById(selectionAnchorClipId) : -1
        if (aRow < 0) { selectOnly(clipId); return }

        var a = clipsModel.get(aRow)
        var b = clipsModel.get(tRow)
        var t0 = Math.min(a.startTime, b.startTime)
        var t1 = Math.max(a.startTime + a.durationSeconds, b.startTime + b.durationSeconds)
        var iA = getTrackIndexFromId(a.trackId)
        var iB = getTrackIndexFromId(b.trackId)
        if (iA < 0 || iB < 0) { selectOnly(clipId); return }
        var lo = Math.min(iA, iB), hi = Math.max(iA, iB)

        var EPS = 0.001
        var out = additive ? selectedClipIds.slice() : []
        for (var ti = lo; ti <= hi; ti++) {
            var tid = getTrackIdFromIndex(ti)
            if (!tid) continue
            var arr = clipIndexByTrack[tid] || []   // sorted ascending by startTime
            for (var k = 0; k < arr.length; k++) {
                var c = arr[k]
                if (c.startTime >= t1 - EPS) break   // sorted - nothing further qualifies
                if (c.startTime + c.durationSeconds <= t0 + EPS) continue
                if (out.indexOf(c.clipId) === -1) out.push(c.clipId)
            }
        }
        selectedClipIds = out
        selectedClipId = clipId
        clipSelectionTouched()
        // selectionAnchorClipId deliberately untouched - see comment above.
    }

    // === CLIPBOARD / PUSH ===
    property alias clipboard: clipClipboard
    ClipClipboard { id: clipClipboard; timeline: timelineContainer }

    // Push: Paste and the bin drop may move clips to make room.
    // Both are remembered app-wide.
    property bool pushEnabled: String(Backend.getSetting("editing/push", "off")) === "on"
    property string pushMode: String(Backend.getSetting("editing/pushMode", "all"))   // "all" (whole timeline) | "next" (next clip only)
    readonly property string activePushMode: pushEnabled ? pushMode : "off"

    function setPushEnabled(on) {
        pushEnabled = on
        Backend.setSetting("editing/push", on ? "on" : "off")
    }
    function setPushMode(mode) {
        pushMode = mode
        Backend.setSetting("editing/pushMode", mode)
    }

    function openPasteAttributes() { pasteAttributesDialog.present() }
    PasteAttributesDialog {
        id: pasteAttributesDialog
        clipboard: clipClipboard
        readonly property var mainWin: timelineContainer.Window.window
        transientParent: mainWin
        x: mainWin ? mainWin.x + (mainWin.width - width) / 2 : 100
        y: mainWin ? mainWin.y + (mainWin.height - height) / 2 : 100
    }

    // === SPEED ===
    // Of a clip's media: 2 = twice as fast. startTime and durationSeconds are the
    // timeline's, sourceOffset and every keyframe the media's own time.
    readonly property real minClipSpeed: 0.1        // = ClipBuilder::kMinSpeed, kMaxSpeed
    readonly property real maxClipSpeed: 10
    function speedText(speed) { return parseFloat((speed * 100).toFixed(3)) + "%" }

    // The clips the command is for: the selected ones when `clipId` is one of them.
    function speedClips(clipId) {
        var ids = selectedClipIds.indexOf(clipId) >= 0 ? selectedClipIds : [clipId]
        return ids.filter(function(id) {
            var row = findClipRowById(id)
            return row >= 0 && clipsModel.get(row).clipKind !== "title"
        })
    }
    // What a new speed changes: {ok, reason, text, ids: with the linked halves, changes: Map clipId -> {start, duration}}
    function speedPlan(clipIds, speed, ripple) {
        var no = function(why) { return { ok: false, reason: why, text: "", ids: [], changes: new Map() } }
        if (!(speed >= minClipSpeed - 1e-9 && speed <= maxClipSpeed + 1e-9))
            return no("The speed can be " + speedText(minClipSpeed) + " to " + speedText(maxClipSpeed) + ".")
        var all = clipsArray(), byId = new Map(), ids = [], fps = projectFps()
        all.forEach(function(c) { byId.set(c.clipId, c) })
        clipIds.forEach(function(id) {
            var c = byId.get(id)
            if (!c) return
            ;[id, c.isLinked ? c.linkedClipId : ""].forEach(function(x) { if (byId.has(x) && ids.indexOf(x) < 0) ids.push(x) })
        })
        if (ids.length === 0) return no("The clip is not there.")
        var deltas = new Map(), was = 0, will = 0, first = byId.get(ids[0])
        for (var i = 0; i < ids.length; i++) {
            var c = byId.get(ids[i])
            if (c.clipKind === "title") return no("A title has no speed.")
            if (isClipLocked(ids[i])) return no("Track " + c.trackId + " is locked.")
            var lacks = speed !== 1 && timelineEngine ? timelineEngine.speedMissing(c.hasAudio) : ""
            if (lacks) return no(lacks)
            // the same part of the media; never a frame beyond it
            var d = Math.floor(c.durationSeconds * (c.speed || 1) / speed * fps + 0.02) / fps
            if (d < 1 / fps) return no("The clip would be shorter than a frame.")
            if (Math.abs(speed - (c.speed || 1)) < 1e-9) d = c.durationSeconds
            if (Math.abs(d - c.durationSeconds) > 1e-6) deltas.set(ids[i], d - c.durationSeconds)
            if (c === first) { was = c.durationSeconds; will = d }
        }
        var locked = tracksArray().filter(function(t) { return t.locked }).map(function(t) { return t.trackId })
        var r = Planner.changeLengths(all, deltas, !ripple ? "off" : rippleAllTracks ? "all" : "track", locked, fps)
        if (!r.ok) return no("Not possible: " + r.reason + "." + (ripple ? "" : " Ripple makes room for it."))
        return { ok: true, reason: "", ids: ids, changes: r.changes, text: "Length: " + clipLengthText(was) + " \u2192 " + clipLengthText(will) }
    }
    // One undo step; the linked halves too. "" or why not.
    function setClipsSpeed(clipIds, speed, ripple) {
        var p = speedPlan(clipIds, speed, ripple === undefined ? rippleEditEnabled : ripple)
        if (!p.ok) { showTimelineNotice(p.reason); return p.reason }
        beginUndoableEdit()
        p.ids.forEach(function(id) { clipsModel.setProperty(findClipRowById(id), "speed", speed) })
        writeClipSpans(p.changes)
        effectsRevision++                                   // the keyframe editors read the timing anew
        if (updateTimelineEngine) updateTimelineEngine()
        Qt.callLater(checkAllClipNeighbors)
        commitUndoableEdit("Clip speed " + speedText(speed))
        return ""
    }
    ClipSpeedDialog {
        id: clipSpeedDialog
        timeline: timelineContainer
        readonly property var mainWin: timelineContainer.Window.window
        transientParent: mainWin
        x: mainWin ? mainWin.x + (mainWin.width - width) / 2 : 100
        y: mainWin ? mainWin.y + (mainWin.height - height) / 2 : 100
    }
    readonly property alias speedDialog: clipSpeedDialog

    // === UNDO/REDO ===
    // A step stores the OPERATION: what the edit changed, both ways. No edit
    // describes its own inverse (the model's invariants are cross-row:
    // transitions, linked partners, ripple): UndoStack.cpp compares the state
    // before and after the edit and keeps the difference.
    //
    // The stacks live in C++ (src/core/edit/UndoStack.h): one UndoHistory per
    // panel. It shows the ACTIVE timeline's history and keeps the others' by
    // id (TimelineStore.switchTo() swaps them). Serializing and restoring
    // the model stay here.
    UndoHistory {
        id: undoHistoryObj
        limit: timelineContainer.undoStackLimit
    }
    property alias undoHistory: undoHistoryObj
    readonly property int undoStackLimit: 1000   // steps are small (UndoStack.h)
    readonly property int undoCount: undoHistory.undoCount
    readonly property int redoCount: undoHistory.redoCount
    readonly property string undoPendingBefore: undoHistory.pendingBefore   // BEFORE-state of the open scope
    readonly property int undoDepth: undoHistory.depth                     // nesting (e.g. delete -> removeTransition)
    property bool undoRestoreInProgress: false

    // A restore clear()s clipsModel, which destroys the delegate whose
    // MouseArea holds the mouse grab mid-gesture - the exact hazard
    // windowAdditiveOnly exists for. Ctrl+Z is reachable with the mouse
    // button held down. No guard against in-flight setClips() is needed:
    // TimelineEngine already defers and supersedes clip lists itself.
    readonly property bool undoBusy: windowAdditiveOnly || undoRestoreInProgress
    readonly property bool canUndo: undoCount > 0 && !undoBusy
    readonly property bool canRedo: redoCount > 0 && !undoBusy

    function clipsArray() {
        var out = []
        for (var i = 0; i < clipsModel.count; i++) {
            out.push(clipRecord(clipsModel.get(i)))
        }
        return out
    }

    // One clip / track as the undo history stores it: always the same keys in
    // the same order, from a model row or from a stored timeline's object.
    function clipRecord(c) {
        var o = {
            clipId: c.clipId, trackId: c.trackId,
            itemName: c.itemName, itemPath: c.itemPath,
            startTime: c.startTime, durationSeconds: c.durationSeconds,
            sourceOffset: c.sourceOffset || 0,
            hasVideo: c.hasVideo || false, hasAudio: c.hasAudio || false,
            hasTransition: c.hasTransition || false,
            transitionDuration: c.transitionDuration || 0,
            transitionType: c.transitionType || "",
            transitionCutOffset: c.transitionCutOffset !== undefined ? c.transitionCutOffset : (c.transitionDuration || 0) / 2.0,
            transitionOriginalBId: c.transitionOriginalBId || "",
            transitionOriginalStartB: c.transitionOriginalStartB || 0,
            transitionAudioTrimA: c.transitionAudioTrimA || 0,
            linkGroupId: c.linkGroupId || "", linkedClipId: c.linkedClipId || "",
            isLinked: c.isLinked || false,
            sourceItemId: c.sourceItemId || "", waveformPath: c.waveformPath || "",
            effects: c.effects || "",
            clipKind: c.clipKind || "", titleParams: c.titleParams || ""
        }
        // wipe softness/direction: only stored when not the default, so
        // projects/snapshots without them are unchanged
        if (c.transitionBorder) o.transitionBorder = c.transitionBorder
        if (c.transitionInvert) o.transitionInvert = true
        // another timeline as a clip (NestedTimelines.js)
        if (c.timelineRef) { o.timelineRef = c.timelineRef; o.nestedLength = c.nestedLength || 0 }
        if (c.nestedCut) o.nestedCut = c.nestedCut
        if (c.speed && c.speed !== 1) o.speed = c.speed
        return o
    }

    // Per-clip effects stack accessors. Stored as a JSON array string on
    // the clip row (not a nested ListModel role - QML ListModel can't hold
    // arrays of objects as a role value). Each entry: {id, type, enabled,
    // params: {...}}.
    //
    // effectsRevision exists purely so QML bindings that depend on effects
    // content can force a re-evaluation. clipEffects()/setClipEffects()
    // read/write through ListModel.get()/setProperty(), which does NOT
    // participate in QML's automatic property-dependency tracking the way
    // a delegate's `model.effects` role binding would - a binding like
    // `model: timelinePanel.currentEffects()` would silently never
    // re-evaluate after the first call otherwise. Bump this, and have the
    // dependent binding read it (even via an unused comma-expression), to
    // force a refresh.
    property int effectsRevision: 0

    // ---- Colour grade entry (Colour tab) ----
    // The stored effects array may also hold ONE {"type":"grade", nodes:[...]}
    // entry (ClipEffects.h: it always runs after the list, wherever it sits).
    // Only setClipGrade() writes it. clipEffects() is the LIST (grade left
    // out) - every effect writer works on that, and indexes into it - and
    // setClipEffects() puts the clip's current grade back untouched, so no
    // writer can lose or move it. These are the only places that know.
    function isGradeEntry(e) { return !!e && e.type === "grade" }

    // Every stored entry, grade included ([] when none / unparsable).
    function clipEffectsRaw(clipId) {
        var row = findClipRowById(clipId)
        if (row < 0) return []
        var raw = clipsModel.get(row).effects || ""
        if (raw === "" || raw === "[]") return []
        try { return JSON.parse(raw) } catch (e) { console.error("clipEffects: corrupt effects JSON for", clipId, e); return [] }
    }

    // The effect list WITHOUT the grade entry.
    function clipEffects(clipId) {
        return clipEffectsRaw(clipId).filter(function(e) { return !isGradeEntry(e) })
    }

    // The grade of the whole timeline (Colour tab, Timeline mode): it runs on the
    // finished picture, under the subtitles. The grade functions below take
    // timelineGradeId as the id of a "clip" for it. null = none.
    readonly property string timelineGradeId: "@timeline"
    property var timelineGrade: null
    function gradeRecords() { return timelineGrade ? [timelineGrade] : [] }
    function setGradeRecords(list) {
        var g = list && list.length > 0 ? list[0] : null
        if (JSON.stringify(g) === JSON.stringify(timelineGrade)) return
        timelineGrade = g
        effectsRevision++
    }
    function pushTimelineGrade() { if (timelineEngine) timelineEngine.setTimelineGrade(timelineGrade ? JSON.stringify(timelineGrade) : "") }
    onTimelineGradeChanged: pushTimelineGrade()
    onTimelineEngineChanged: pushTimelineGrade()

    // The clip's grade entry, or null.
    function clipGrade(clipId) {
        if (clipId === timelineGradeId) return timelineGrade ? JSON.parse(JSON.stringify(timelineGrade)) : null    // the caller may change it
        var all = clipEffectsRaw(clipId)
        for (var i = 0; i < all.length; i++) if (isGradeEntry(all[i])) return all[i]
        return null
    }

    // list (any grade entry in it dropped) + grade appended (if not null).
    function withGrade(list, grade) {
        var out = (list || []).filter(function(e) { return !isGradeEntry(e) })
        if (grade) out.push(grade)
        return out
    }

    // Sets (gradeObj) or removes (null) the clip's grade as ONE undo step
    // ("Edit grade"), the list untouched. gradeObj: {id, type: "grade",
    // enabled, nodes: [...]} (type is forced to "grade", a missing id is
    // "grade", missing enabled = true). false = no such clip.
    function normalizedGrade(gradeObj) {
        if (!gradeObj) return null
        var g = JSON.parse(JSON.stringify(gradeObj))
        g.type = "grade"
        if (g.id === undefined || g.id === "") g.id = "grade"
        if (g.enabled === undefined) g.enabled = true
        if (!g.nodes) g.nodes = []
        return g
    }

    function setClipGrade(clipId, gradeObj, label) {
        if (clipId === timelineGradeId) {
            var tg = normalizedGrade(gradeObj)
            beginUndoableEdit()
            setGradeRecords(tg && tg.nodes.length ? [tg] : [])
            commitUndoableEdit(label || (tg ? "Edit timeline grade" : "Remove timeline grade"))
            return true
        }
        var row = findClipRowById(clipId)
        if (row < 0 || refuseLockedClip(clipId)) return false
        var g = normalizedGrade(gradeObj)
        beginUndoableEdit()
        clipsModel.setProperty(row, "effects", JSON.stringify(withGrade(clipEffects(clipId), g)))
        effectsRevision++
        if (updateTimelineEngine) updateTimelineEngine()
        commitUndoableEdit(label || (g ? "Edit grade" : "Remove grade"))
        return true
    }

    // The same grade (a deep copy per clip; null = remove) on several clips
    // as ONE undo step (Colour tab: paste / remove on the selection). Returns
    // the number of clips written.
    // from (clipMedia() of the clip the grade was copied from): its keyframes are in
    // that clip's media time. The same media: they stay on the same pictures. Other
    // media: they keep their distance from the start of the clip.
    function clipMedia(clipId) {
        if (clipId === timelineGradeId) return { itemPath: "", sourceOffset: 0 }
        var row = findClipRowById(clipId)
        return row < 0 ? null : { itemPath: clipsModel.get(row).itemPath || "", sourceOffset: clipsModel.get(row).sourceOffset || 0 }
    }
    // An object belongs to one recording: a node that uses it cannot go onto another one.
    function withoutForeignMasks(gradeObj, clipId) {
        var media = Speech.plainPath(String((clipMedia(clipId) || {}).itemPath || ""))
        var foreign = function(n) { return !!n.params && !!n.params.objectMask && !root.objects.object(media, n.params.objectMask.object) }
        if (!gradeObj || !(gradeObj.nodes || []).some(foreign)) return gradeObj
        var g = JSON.parse(JSON.stringify(gradeObj))
        g.nodes.forEach(function(n) { if (foreign(n)) delete n.params.objectMask })
        showTimelineNotice("The object mask was left out: its object belongs to another recording.")
        return g
    }
    // A Track Between node (GradeGraph.js) needs tracks above and a picture to cut from.
    function canHaveBetween(clipId) {
        var row = clipId === timelineGradeId ? -1 : findClipRowById(clipId)
        return row >= 0 && clipsModel.get(row).clipKind !== "title"
    }
    function withoutBetween(gradeObj, clipId) {
        var node = gradeObj ? GradeGraph.betweenOf(gradeObj) : null
        if (!node || canHaveBetween(clipId)) return gradeObj
        var g = JSON.parse(JSON.stringify(gradeObj))
        GradeGraph.materialize(g)
        GradeGraph.nodeById(g, node.id).locked = false
        GradeGraph.removeNode(g, node.id)
        showTimelineNotice("The Track Between node was left out: it works on video clips only.")
        return g.nodes.length ? g : null
    }
    // The video tracks above a track, the lowest first: [{ trackId, name }]
    function videoTracksAbove(trackId) {
        var n = parseInt(String(trackId).substring(1)), out = []
        for (var i = 0; i < tracksModel.count; i++) {
            var t = tracksModel.get(i)
            if (t.type === "video" && parseInt(t.trackId.substring(1)) > n) out.push({ trackId: t.trackId, name: t.name || "" })
        }
        return out.sort(function(a, b) { return parseInt(a.trackId.substring(1)) - parseInt(b.trackId.substring(1)) })
    }
    function gradeOnClip(gradeObj, clipId, from) {
        gradeObj = withoutForeignMasks(withoutBetween(gradeObj, clipId), clipId)
        var to = from && gradeObj ? clipMedia(clipId) : null
        if (!to || (to.itemPath !== "" && to.itemPath === from.itemPath) || !GradeKeys.has(gradeObj)) return gradeObj
        return GradeKeys.shift(gradeObj, to.sourceOffset - from.sourceOffset)
    }
    // (separate from setClipsGrade(): C++ calls that one with exactly three arguments)
    function setClipsGrade(clipIds, gradeObj, label) { return setClipsGradeFrom(clipIds, gradeObj, label, null) }
    function setClipsGradeFrom(clipIds, gradeObj, label, from) {
        var rows = []
        if (clipIds.length === 1 && clipIds[0] === timelineGradeId)
            return setClipGrade(timelineGradeId, gradeOnClip(gradeObj, timelineGradeId, from), label) ? 1 : 0
        clipIds = unlockedClipIds(clipIds)
        for (var i = 0; i < clipIds.length; i++) {
            var r = findClipRowById(clipIds[i])
            if (r >= 0) rows.push([clipIds[i], r])
        }
        if (!rows.length) return 0
        beginUndoableEdit()
        for (var k = 0; k < rows.length; k++) {
            var g = normalizedGrade(gradeOnClip(gradeObj, rows[k][0], from))
            clipsModel.setProperty(rows[k][1], "effects", JSON.stringify(withGrade(clipEffects(rows[k][0]), g)))
        }
        effectsRevision++
        if (updateTimelineEngine) updateTimelineEngine()
        commitUndoableEdit(label || (gradeObj ? "Paste grade" : "Remove grade"))
        return rows.length
    }

    // Used by EffectKeyframeEditor.qml to map its own time axis (clip
    // MEDIA time, the same base ClipEffects.cpp's animated-param
    // keyframes use) to/from the clip's position on the timeline, and
    // to know the clip's media window for its curve plot. Returns null
    // if the clip no longer exists (e.g. deleted while its inspector
    // row was still open).
    function clipTiming(clipId) {
        if (clipId === timelineGradeId) return { startTime: 0, durationSeconds: contentEndSeconds, sourceOffset: 0, speed: 1 }
        var row = findClipRowById(clipId)
        if (row < 0) return null
        var c = clipsModel.get(row)
        return { startTime: c.startTime, durationSeconds: c.durationSeconds, sourceOffset: c.sourceOffset || 0, speed: c.speed || 1 }
    }

    // pushToEngine=true (default) also calls updateTimelineEngine() so GES
    // picks up the change immediately - callers doing a batch of changes
    // (e.g. drag-reorder of several entries) can pass false and update once.
    // effectsArray is the LIST (clipEffects()); the clip's current grade entry
    // is kept as it is (a grade entry inside effectsArray is ignored - only
    // setClipGrade() writes the grade).
    function setClipEffects(clipId, effectsArray, pushToEngine) {
        if (refuseLockedClip(clipId)) return
        writeEffectList(clipId, effectsArray, pushToEngine)
    }
    // The write itself, without the lock check: only the canvas size change
    // (rescaleClipTransforms) uses it directly.
    function writeEffectList(clipId, effectsArray, pushToEngine) {
        var row = findClipRowById(clipId)
        if (row < 0) return
        clipsModel.setProperty(row, "effects", JSON.stringify(withGrade(effectsArray, clipGrade(clipId))))
        effectsRevision++
        if (pushToEngine !== false && updateTimelineEngine) updateTimelineEngine()
    }

    // ---- Effect edits as single undo steps (EditCommands entry points) ----
    // Same begin + setClipEffects + commit sequence the Effect Stack
    // inspector's writeEffects() runs, callable without a selected clip.
    //
    // Entries coming from C++ (QVariantMap) arrive with their keys sorted;
    // rebuild them in makeEffectEntry()'s order (id, type, name, enabled,
    // params, then anything else as given) so the stored JSON reads the
    // same as one written by the inspector. A missing id is generated,
    // a missing enabled means true.
    function canonicalEffectEntry(e) {
        var out = {}
        out.id = (e.id !== undefined && e.id !== "") ? e.id
               : "fx_" + Date.now() + "_" + Math.floor(Math.random() * 10000)
        out.type = e.type
        if (e.name !== undefined) out.name = e.name
        out.enabled = (e.enabled === undefined) ? true : (e.enabled === true)
        out.params = e.params || {}
        for (var k in e) {
            if (!(k in out)) out[k] = e[k]
        }
        return out
    }

    // Replaces the clip's whole effect stack. false = no such clip.
    function writeClipEffects(clipId, effectsArray, label) {
        if (findClipRowById(clipId) < 0) return false
        var list = []
        for (var i = 0; i < (effectsArray || []).length; i++) list.push(canonicalEffectEntry(effectsArray[i]))
        if (refuseLockedClip(clipId)) return false
        beginUndoableEdit()
        setClipEffects(clipId, list, true)
        commitUndoableEdit(label || "Edit effects")
        return true
    }

    function effectIndexById(effects, effectId) {
        for (var i = 0; i < effects.length; i++) {
            if (effects[i].id === effectId) return i
        }
        return -1
    }

    // "Toggle effect" (the inspector's label). Returns false when the clip
    // or effect does not exist; true also when it already had that state
    // (then nothing is written and no undo step is made).
    function setClipEffectEnabled(clipId, effectId, enabled) {
        if (refuseLockedClip(clipId)) return false
        var effects = clipEffects(clipId)
        var i = effectIndexById(effects, effectId)
        if (i < 0) return false
        if ((effects[i].enabled !== false) === (enabled === true)) return true
        effects[i].enabled = (enabled === true)
        beginUndoableEdit()
        setClipEffects(clipId, effects, true)
        commitUndoableEdit("Toggle effect")
        return true
    }

    // Merges params into one effect's params (other params untouched).
    // label defaults to "Adjust <effect name or type>".
    function setClipEffectParams(clipId, effectId, params, label) {
        if (refuseLockedClip(clipId)) return false
        var effects = clipEffects(clipId)
        var i = effectIndexById(effects, effectId)
        if (i < 0) return false
        if (!effects[i].params) effects[i].params = {}
        for (var k in params) effects[i].params[k] = params[k]
        beginUndoableEdit()
        setClipEffects(clipId, effects, true)
        commitUndoableEdit(label || ("Adjust " + (effects[i].name || effects[i].type)))
        return true
    }

    // "Remove <effect name or type>" (the inspector uses its display name).
    function removeClipEffect(clipId, effectId) {
        if (refuseLockedClip(clipId)) return false
        var effects = clipEffects(clipId)
        var i = effectIndexById(effects, effectId)
        if (i < 0) return false
        var name = effects[i].name || effects[i].type
        effects.splice(i, 1)
        beginUndoableEdit()
        setClipEffects(clipId, effects, true)
        commitUndoableEdit("Remove " + name)
        return true
    }

    // ---- Clip transform rescale on a project-size change ----------------
    // A "transform" effect holds fposx/fposy/fwidth/fheight in ABSOLUTE
    // canvas pixels (static numbers, or {"kf":[{t,v},...]} animations).
    // This is the ONE place that knows how those values follow a canvas
    // change from oldW x oldH to newW x newH ("cover, centred, no
    // distortion"):
    //   s = max(newW/oldW, newH/oldH)
    //   w' = w*s, h' = h*s,
    //   x' = x*s + (newW - oldW*s)/2,  y' = y*s + (newH - oldH*s)/2
    // Other effect types and non-pixel params (alpha, rotation, ...) are
    // never touched. A transform whose four static values are all 0 is the
    // untouched "Position and Zoom" placeholder and is skipped.
    function transformIsPlaceholder(params) {
        var names = ["fposx", "fposy", "fwidth", "fheight"]
        for (var i = 0; i < names.length; i++) {
            var v = params[names[i]]
            if (v === undefined) continue
            if (typeof v === "object") return false   // animated
            if (Number(v) !== 0) return false
        }
        return true
    }

    // Number of clips that carry at least one real (non-placeholder) transform.
    function countTransformClips() {
        var n = 0
        for (var i = 0; i < clipsModel.count; i++) {
            if (effectsHaveRealTransform(clipEffects(clipsModel.get(i).clipId))) n++
        }
        return n
    }

    // True when an effect list (parsed effects JSON) holds a real
    // (non-placeholder) transform. Also used on a STORED timeline's clips
    // (TimelineStore.countStateTransforms).
    function effectsHaveRealTransform(fx) {
        for (var j = 0; j < (fx ? fx.length : 0); j++) {
            if (fx[j].type === "transform" && fx[j].params && !transformIsPlaceholder(fx[j].params)) return true
        }
        return false
    }

    function rescaleTransformValue(name, v, oldW, oldH, newW, newH) {
        var s = Math.max(newW / oldW, newH / oldH)
        if (name === "fposx") return v * s + (newW - oldW * s) / 2
        if (name === "fposy") return v * s + (newH - oldH * s) / 2
        return v * s // fwidth / fheight
    }

    // The rescale maths on ONE clip's parsed effect list (in place): every
    // real transform's fposx/fposy/fwidth/fheight (static values and
    // keyframes) from an oldW x oldH frame to newW x newH. Returns true when
    // something changed. Shared by rescaleClipTransforms() (the live
    // timeline) and TimelineStore.rescaleStateTransforms() (a stored,
    // non-active timeline's clips); entries other than "transform" (the
    // grade too) are left alone.
    function rescaleEffectsTransforms(fx, oldW, oldH, newW, newH) {
        if (!fx || !(oldW > 0 && oldH > 0 && newW > 0 && newH > 0)) return false
        var names = ["fposx", "fposy", "fwidth", "fheight"]
        var dirty = false
        for (var j = 0; j < fx.length; j++) {
            if (fx[j].type !== "transform" || !fx[j].params) continue
            var params = fx[j].params
            if (transformIsPlaceholder(params)) continue
            for (var k = 0; k < names.length; k++) {
                var nm = names[k]
                var pv = params[nm]
                if (pv === undefined || pv === null) continue
                if (typeof pv === "object") {
                    if (!pv.kf) continue
                    for (var q = 0; q < pv.kf.length; q++)
                        pv.kf[q].v = rescaleTransformValue(nm, Number(pv.kf[q].v), oldW, oldH, newW, newH)
                } else {
                    params[nm] = rescaleTransformValue(nm, Number(pv), oldW, oldH, newW, newH)
                }
                dirty = true
            }
        }
        return dirty
    }

    // No undo step of its own: TimelineStore.pushSettingsStep() has made one
    // (old canvas + old transforms) before the canvas changed. Does NOT push
    // to the engine: the caller follows
    // with a single updateTimelineEngine() (together with the canvas change
    // that triggered this) so there is exactly one rebuild. Returns the
    // number of clips changed.
    function rescaleClipTransforms(oldW, oldH, newW, newH) {
        if (!(oldW > 0 && oldH > 0 && newW > 0 && newH > 0)) return 0
        var changed = 0
        for (var i = 0; i < clipsModel.count; i++) {
            var id = clipsModel.get(i).clipId
            var fx = clipEffects(id)
            if (rescaleEffectsTransforms(fx, oldW, oldH, newW, newH)) { writeEffectList(id, fx, false); changed++ }
        }
        console.log("rescaleClipTransforms:", oldW + "x" + oldH, "->", newW + "x" + newH, "-", changed, "clips")
        return changed
    }

    // ---- Clip fitting (project default + inspector "Fit to frame") ------
    // Fits a source of w x h (square pixels) into the W x H canvas and
    // returns the absolute-pixel transform rect {fposx,fposy,fwidth,fheight}:
    //   scaling: fill s=max(W/w,H/h) | fit s=min(W/w,H/h) | width s=W/w |
    //            height s=H/h | none s=1 | stretch (fwidth=W, fheight=H)
    //   fwidth=w*s, fheight=h*s; anchor H: left 0 | center (W-fwidth)/2 |
    //   right W-fwidth; anchor V likewise. Values rounded to 0.01 px.
    // The ONE place that knows this maths (drop default + inspector Apply).
    function computeFitRect(w, h, W, H, scaling, ah, av) {
        var fw, fh
        if (scaling === "stretch") { fw = W; fh = H }
        else {
            var s
            if (scaling === "fill") s = Math.max(W / w, H / h)
            else if (scaling === "width") s = W / w
            else if (scaling === "height") s = H / h
            else if (scaling === "none") s = 1
            else s = Math.min(W / w, H / h)   // "fit" and anything unknown
            fw = w * s; fh = h * s
        }
        var x = ah === "left" ? 0 : (ah === "right" ? W - fw : (W - fw) / 2)
        var y = av === "top" ? 0 : (av === "bottom" ? H - fh : (H - fh) / 2)
        function r2(v) { return Math.round(v * 100) / 100 }
        return { fposx: r2(x), fposy: r2(y), fwidth: r2(fw), fheight: r2(fh) }
    }

    // Project default as stored: missing keys mean "fit"/centre (projects
    // that pre-date the feature keep their old behaviour; new projects and
    // Kdenlive imports write "fill" explicitly).
    function fitDefaults() {
        return { scaling: String(Backend.getSetting("project/fitScaling", "fit")),
                 ah: String(Backend.getSetting("project/fitAnchorH", "center")),
                 av: String(Backend.getSetting("project/fitAnchorV", "center")) }
    }

    // {w,h} of the project canvas, or null while it is "auto"/unknown.
    function projectCanvasSize() {
        var W = parseInt(Backend.getSetting("project/width", "auto"))
        var H = parseInt(Backend.getSetting("project/height", "auto"))
        return (W > 0 && H > 0) ? { w: W, h: H } : null
    }

    // {w,h} of a bin item from its metadata ("3840x2160"), or null if the
    // metadata is not there (yet).
    function binItemSize(sourceItemId) {
        if (!sourceItemId) return null
        var meta = Backend.projectBinModel.getItemMetadata(sourceItemId)
        var m = meta && meta.resolution ? /^\s*(\d+)\s*x\s*(\d+)/.exec(String(meta.resolution)) : null
        if (!m) return null
        var w = parseInt(m[1]), h = parseInt(m[2])
        return (w > 0 && h > 0) ? { w: w, h: h } : null
    }

    // {w,h} of the clip's source media (bin metadata), or null if unknown.
    // The recording of a clip, "" = it is none (a timeline, a title)
    function clipFile(clipId) {
        var row = findClipRowById(clipId)
        if (row < 0) return ""
        var c = clipsModel.get(row)
        return c.clipKind === "timeline" || c.clipKind === "title" ? "" : c.itemPath || ""
    }

    function clipSourceSize(clipId) {
        var row = findClipRowById(clipId)
        if (row < 0) return null
        return binItemSize(clipsModel.get(row).sourceItemId || "")
    }

    // The shape of the picture the clip's effects and grade work on (never null).
    function pictureSize(clipId) {
        var s = clipId === timelineGradeId ? null : clipSourceSize(clipId)
        return s || projectCanvasSize() || { w: 1920, h: 1080 }
    }

    // The transform effect entry a NEWLY placed clip gets from the project
    // default, or null when none is needed: canvas/source size unknown
    // (never guess), or the result equals what GES does on its own
    // (aspect-preserving fit, centred) - e.g. source == canvas.
    function defaultFitEffectFor(sourceItemId) {
        var cv = projectCanvasSize(), src = binItemSize(sourceItemId)
        if (!cv || !src) return null
        var d = fitDefaults()
        var r = computeFitRect(src.w, src.h, cv.w, cv.h, d.scaling, d.ah, d.av)
        var g = computeFitRect(src.w, src.h, cv.w, cv.h, "fit", "center", "center")
        if (Math.abs(r.fposx - g.fposx) < 0.5 && Math.abs(r.fposy - g.fposy) < 0.5
                && Math.abs(r.fwidth - g.fwidth) < 0.5 && Math.abs(r.fheight - g.fheight) < 0.5)
            return null
        return { id: "fx_" + Date.now() + "_" + Math.floor(Math.random() * 10000),
                 type: "transform", enabled: true, params: r }
    }

    // Places a Project Bin item on the timeline as ONE undo step ("Add
    // clip"). Extracted from TimelineDropArea.onDropped so the drag-and-drop
    // and EditCommands.addClip() (MCP add_clip) share one code path. The
    // CALLER validates (tracks, overlap, locks) and picks the tracks.
    //   o: {sourceItemId, itemName, itemPath, clipKind ("title" | "timeline" | ""),
    //       timelineRef + nestedLength (a "timeline"),
    //       titleParams, videoTrackId (the main track: video, or an audio
    //       track for audio-only media), audioTrackId ("" = no linked
    //       audio), startTime, durationSeconds, sourceOffset (default 0),
    //       hasAudio / hasVideo (fallbacks when there is no sourceItemId),
    //       logKind ("drop" = the UI's operation-log names),
    //       videoEffects / audioEffects (MCP add_clip: entries written onto
    //       the new video-or-title / audio clip in the SAME undo step; ids
    //       already assigned by the caller; a "transform" among the video
    //       ones replaces the project's default clip-fit transform),
    //       deferEngine (true: skip updateTimelineEngine() and the neighbour
    //       check - placeBinClips() does them once for the whole batch)}
    // Returns {videoClipId, audioClipId, clipId, effects} ("" when not
    // created; effects: [{clipId, effectId, type, isDefaultFit}] of every
    // effect the new clips got, the default fit transform included).
    // "" or the locked track a bin placement would have to write to.
    function lockedTrackOfPlacement(o) {
        if (isTrackLocked(o.videoTrackId)) return o.videoTrackId
        if (o.clipKind === "title" || !o.audioTrackId || getTrackType(o.videoTrackId) !== "video") return ""
        var id = o.sourceItemId || ""
        var audio = id ? Backend.projectBinModel.itemHasAudio(id) : (o.hasAudio !== false)
        var video = id ? Backend.projectBinModel.itemHasVideo(id) : (o.hasVideo !== false)
        return audio && video && isTrackLocked(o.audioTrackId) ? o.audioTrackId : ""
    }

    function placeBinClip(o) {
        var lockedTrack = lockedTrackOfPlacement(o)
        if (lockedTrack !== "") {
            lockedNotice(lockedTrack)
            return { videoClipId: "", audioClipId: "", clipId: "", effects: [] }
        }
        // another timeline (TimelineStore.nestedPlacement() gives the values)
        var nested = o.clipKind === "timeline"
        var refused = nested ? workspace.timelineStore.prepareNesting([o.timelineRef]) : ""
        if (refused !== "") {
            showTimelineNotice("Cannot place it: " + refused)
            return { videoClipId: "", audioClipId: "", clipId: "", effects: [] }
        }
        function clipRow(r) {
            if (nested) { r.clipKind = "timeline"; r.timelineRef = o.timelineRef; r.nestedLength = o.nestedLength }
            return r
        }
        beginUndoableEdit()
        var sourceItemId = o.sourceItemId || ""
        var videoTrackId = o.videoTrackId
        var audioTrackId = o.audioTrackId || ""
        var dropTime = o.startTime
        var ds = o.durationSeconds
        var offset = o.sourceOffset || 0
        var ui = (o.logKind === "drop")
        // Live lookup at placement time (not a drag-start snapshot).
        var hasAudioTrack = sourceItemId ? Backend.projectBinModel.itemHasAudio(sourceItemId) : (o.hasAudio !== false)
        var hasVideoTrack = sourceItemId ? Backend.projectBinModel.itemHasVideo(sourceItemId) : (o.hasVideo !== false)

        // Unique ids even for two placements within one millisecond.
        var timestamp = Date.now()
        while (findClipRowById("clip_v_" + timestamp) >= 0 || findClipRowById("clip_a_" + timestamp) >= 0
               || findClipRowById("title_" + timestamp) >= 0)
            timestamp++

        var waveformPath = ""
        if (sourceItemId && Backend.cacheManager.isWaveformReady(sourceItemId))
            waveformPath = Backend.cacheManager.getWaveformPath(sourceItemId)

        var targetTrackType = getTrackType(videoTrackId)
        var res = { videoClipId: "", audioClipId: "", clipId: "", effects: [] }
        var vfx = o.videoEffects || []
        var afx = o.audioEffects || []
        // Writes a caller-supplied stack onto a just-appended clip row (no
        // engine push: the caller's single update covers it) and records the
        // ids for the result.
        function applyNewEffects(clipId, list) {
            if (!list || list.length === 0) return
            var canon = []
            for (var i = 0; i < list.length; i++) {
                var ce = canonicalEffectEntry(list[i])
                canon.push(ce)
                res.effects.push({ clipId: clipId, effectId: ce.id, type: ce.type, isDefaultFit: false })
            }
            setClipEffects(clipId, canon, false)
        }

        if (o.clipKind === "title") {
            // TITLE bin item: a generated clip with no file behind it, so no
            // V+A split and no link group. The params are a STAMPED COPY of
            // the bin item's params as of this placement - editing the bin
            // entry afterwards deliberately does not reach back into clips
            // already placed.
            var titleClipId = "title_" + timestamp
            var titleLabel = (o.itemName || "Title").substring(0, 24)
            var titleJson = o.titleParams || Backend.defaultTitleParams(titleLabel)
            // Every clip is sourced from a Project Bin item. Dragged FROM
            // the bin it exists already; dragged from the Generators
            // tab there is none yet, so mint one here (it lands in
            // the "Virtual" pseudo-folder).
            var titleItemId = sourceItemId
            if (!titleItemId && Backend.projectBinModel.addTitleItem)
                titleItemId = Backend.projectBinModel.addTitleItem(titleLabel, titleJson) || ""
            clipsModel.append({
                clipId: titleClipId,
                trackId: videoTrackId,
                itemName: titleLabel,
                itemPath: "",
                startTime: dropTime,
                durationSeconds: ds,
                hasVideo: true,
                hasAudio: false,
                sourceOffset: 0,
                hasTransition: false,
                linkGroupId: "",
                linkedClipId: "",
                isLinked: false,
                sourceItemId: titleItemId,
                waveformPath: "",
                clipKind: "title",
                titleParams: titleJson
            })
            Backend.logOperation(ui ? "title_drop" : "mcp_add_title", {
                clipId: titleClipId, trackId: videoTrackId,
                startTime: dropTime, durationSeconds: ds, itemName: titleLabel,
                binItemId: titleItemId
            })
            res.videoClipId = titleClipId
            res.clipId = titleClipId
            applyNewEffects(titleClipId, vfx)
        } else if (targetTrackType === "audio") {
            // Audio track: single audio-only clip
            var audioOnlyClipId = "clip_a_" + timestamp
            clipsModel.append(clipRow({
                clipId: audioOnlyClipId,
                trackId: videoTrackId,
                itemName: o.itemName,
                itemPath: o.itemPath,
                startTime: dropTime,
                durationSeconds: ds,
                hasVideo: false,
                hasAudio: true,
                sourceOffset: offset,
                hasTransition: false,
                linkGroupId: "",
                linkedClipId: "",
                isLinked: false,
                sourceItemId: sourceItemId,
                waveformPath: waveformPath
            }))
            Backend.logOperation(ui ? "clip_drop" : "mcp_add_clip", {
                clipId: audioOnlyClipId, trackId: videoTrackId,
                startTime: dropTime, durationSeconds: ds, itemName: o.itemName
            })
            res.audioClipId = audioOnlyClipId
            res.clipId = audioOnlyClipId
            applyNewEffects(audioOnlyClipId, afx)
        } else {
            // Video track: video + audio split with linked pair
            var videoClipId = "clip_v_" + timestamp
            var audioClipId = "clip_a_" + timestamp
            var linkGroupId = "link_" + timestamp
            var canCreateAudioClip = audioTrackId !== "" && hasAudioTrack && hasVideoTrack

            // (No video-ness gate: audio-only items have no resolution, so
            // they yield null; a still image has one.)
            // A caller-supplied "transform" wins: no second (default fit) one.
            var videoFitJson = ""
            var videoStack = []
            var callerHasTransform = false
            for (var vi = 0; vi < vfx.length; vi++)
                if (vfx[vi].type === "transform") callerHasTransform = true
            var fitFx = callerHasTransform ? null : defaultFitEffectFor(sourceItemId)
            if (fitFx) {
                videoStack.push(fitFx)
                res.effects.push({ clipId: videoClipId, effectId: fitFx.id, type: fitFx.type, isDefaultFit: true })
            }
            for (var vj = 0; vj < vfx.length; vj++) {
                var vce = canonicalEffectEntry(vfx[vj])
                videoStack.push(vce)
                res.effects.push({ clipId: videoClipId, effectId: vce.id, type: vce.type, isDefaultFit: false })
            }
            if (videoStack.length > 0) videoFitJson = JSON.stringify(videoStack)

            clipsModel.append(clipRow({
                clipId: videoClipId,
                trackId: videoTrackId,
                itemName: o.itemName,
                itemPath: o.itemPath,
                startTime: dropTime,
                durationSeconds: ds,
                hasVideo: true,
                hasAudio: false,
                sourceOffset: offset,
                hasTransition: false,
                linkGroupId: canCreateAudioClip ? linkGroupId : "",
                linkedClipId: canCreateAudioClip ? audioClipId : "",
                isLinked: canCreateAudioClip,
                sourceItemId: sourceItemId,
                waveformPath: "",
                // Project "Clip fitting" default (null = nothing to add).
                effects: videoFitJson
            }))
            res.videoClipId = videoClipId
            res.clipId = videoClipId

            if (canCreateAudioClip) {
                clipsModel.append(clipRow({
                    clipId: audioClipId,
                    trackId: audioTrackId,
                    itemName: o.itemName + " (Audio)",
                    itemPath: o.itemPath,
                    startTime: dropTime,
                    durationSeconds: ds,
                    hasVideo: false,
                    hasAudio: true,
                    sourceOffset: offset,
                    hasTransition: false,
                    linkGroupId: linkGroupId,
                    linkedClipId: videoClipId,
                    isLinked: true,
                    sourceItemId: sourceItemId,
                    waveformPath: waveformPath
                }))
                res.audioClipId = audioClipId
                applyNewEffects(audioClipId, afx)
            }

            Backend.logOperation(ui ? "clip_drop" : "mcp_add_clip", {
                videoClipId: videoClipId, videoTrack: videoTrackId,
                audioClipId: canCreateAudioClip ? audioClipId : "",
                audioTrack: canCreateAudioClip ? audioTrackId : "",
                startTime: dropTime, durationSeconds: ds, itemName: o.itemName
            })
        }

        if (!o.deferEngine) {
            if (updateTimelineEngine) updateTimelineEngine()
            Qt.callLater(checkAllClipNeighbors)
        }
        commitUndoableEdit("Add clip")
        return res
    }

    // "Insert at playhead" of the Clip Monitor: onto the active track, with
    // the linked audio as for a bin drop, by the paste rules (Push). o:
    // placeBinClip options without tracks and start time. atEnd: at the end of the timeline instead. Returns false (with a notice) when refused.
    function insertAtPlayhead(o, atEnd) {
        var track = activeTrackId
        var type = getTrackType(track)
        if (!o.ownStreams && o.sourceItemId && Backend.projectBinModel.itemStillRead(o.sourceItemId)) {
            showTimelineNotice("This file is still being read. Try again in a moment.")
            return false
        }
        var hasVideo = o.ownStreams ? o.hasVideo : Backend.projectBinModel.itemHasVideo(o.sourceItemId)
        if (type !== (hasVideo ? "video" : "audio")) {
            showTimelineNotice("Make " + (hasVideo ? "a video" : "an audio") + " track active to insert this clip.")
            return false
        }
        var audio = hasVideo && (o.ownStreams ? o.hasAudio : Backend.projectBinModel.itemHasAudio(o.sourceItemId))
                    ? (getCorrespondingAudioTrack(track) || "") : ""
        var plan = clipClipboard.planAtPlayhead(audio !== "" ? [track, audio] : [track], o.durationSeconds, atEnd === true)
        if (!plan) return false
        o.videoTrackId = track
        o.audioTrackId = audio
        o.startTime = plan.start
        o.logKind = "drop"
        clipClipboard.placeWithPlan(o, plan)
        return true
    }

    // MCP add_clips: several placeBinClip() calls as ONE undo step ("Add
    // clips"), one engine update and one neighbour check at the end (not N).
    // items: array of placeBinClip option objects. Returns the results in
    // order.
    function placeBinClips(items) {
        beginUndoableEdit()
        var results = []
        for (var i = 0; i < items.length; i++) {
            var o = items[i]
            o.deferEngine = true
            results.push(placeBinClip(o))
        }
        if (updateTimelineEngine) updateTimelineEngine()
        Qt.callLater(checkAllClipNeighbors)
        commitUndoableEdit("Add clips")
        return results
    }

    // ---------------------------------------------------------------
    // TITLE (text) CLIPS
    //
    // Same string-blob-on-the-row convention as `effects` above, with
    // its own revision counter for the same reason (ListModel.get()
    // does not participate in QML dependency tracking).
    // ---------------------------------------------------------------
    property int titleParamsRevision: 0

    function isTitleClip(clipId) {
        var row = findClipRowById(clipId)
        if (row < 0) return false
        return (clipsModel.get(row).clipKind || "") === "title"
    }

    function clipTitleParams(clipId) {
        var row = findClipRowById(clipId)
        if (row < 0) return null
        var raw = clipsModel.get(row).titleParams || ""
        if (raw === "") return null
        try { return JSON.parse(raw) }
        catch (e) { console.error("clipTitleParams: corrupt JSON for", clipId, e); return null }
    }

    function setClipTitleParams(clipId, params, pushToEngine) {
        var row = findClipRowById(clipId)
        if (row < 0 || refuseLockedClip(clipId)) return
        clipsModel.setProperty(row, "titleParams", JSON.stringify(params || {}))
        // Keep the timeline label in sync with the text - display only.
        if (params && params.text !== undefined) {
            var label = String(params.text).replace(/\n/g, " ").substring(0, 24)
            clipsModel.setProperty(row, "itemName", label === "" ? "Title" : label)
        }
        titleParamsRevision++
        if (pushToEngine !== false && updateTimelineEngine) updateTimelineEngine()
    }

    // Default duration of a newly added title, in seconds.
    readonly property real defaultTitleDuration: 5.0

    // Picks the video track a new title should land on. Titles must NOT
    // overlap another clip on the SAME layer: GES's "auto-transition"
    // (enabled on this app's timeline) silently inserts a crossfade
    // GESTransitionClip for any same-layer overlap - VERIFIED LIVE in a
    // standalone GES probe - which both fades the title in/out and
    // confuses this panel's own transition bookkeeping
    // (clipTransitionZone() and friends). So the title needs a video
    // track of its own for the time range it covers.
    //
    // It must ALSO end up ABOVE the video it is captioning, and in this
    // app higher track number == higher GES layer priority == composited
    // on top (TimelineEngine::ensureLayers() sorts V* descending and
    // assigns priority 0 to the highest number; tracksModel stores the
    // same order, topmost-first). So the scan goes top-down and STOPS at
    // the first occupied track: a free track found BELOW an occupied one
    // would put the title underneath that clip, where it is invisible -
    // VERIFIED LIVE (test project: video on V2, empty V1 -> the title
    // landed on V1 and nothing showed in the Project Monitor).
    // Returns "" when there is no free track above everything at that
    // range; the caller then tells the user to add a video track.
    // Validates a caller-chosen track (not an auto-picked one - placing a
    // title is a user decision about WHICH layer it should overlay, and
    // guessing "the topmost track" is wrong whenever that track is the
    // one already showing video, since a lower track would render the
    // title UNDER it, not over it). Returns true only if trackId is an
    // unlocked video track with nothing already occupying [start, start+duration).
    function isTrackFreeForTitle(trackId, start, duration) {
        var end = start + duration
        var track = null
        for (var i = 0; i < tracksModel.count; i++) {
            var t = tracksModel.get(i)
            if (t.trackId === trackId) { track = t; break }
        }
        if (!track || track.type !== "video" || track.locked) return false
        for (var j = 0; j < clipsModel.count; j++) {
            var c = clipsModel.get(j)
            if (c.trackId !== trackId) continue
            if (c.startTime < end && (c.startTime + c.durationSeconds) > start) return false
        }
        return true
    }

    // Appends a title clip at `startSeconds` (defaults to the playhead)
    // on `trackId` - the user's own currently-selected track (see the
    // toolbar's "+ Title" button, which resolves this from
    // currentTrackIndex before calling in). Returns the new clipId, or
    // "" if trackId isn't a free, unlocked video track at that time.
    function addTitleClip(trackId, startSeconds, text) {
        var start = (startSeconds === undefined || startSeconds === null)
                    ? (timelineEngine ? timelineEngine.position / 1000.0 : 0)
                    : startSeconds
        if (start < 0) start = 0
        var dur = defaultTitleDuration
        if (trackId && refuseLockedTrack(trackId)) return ""
        if (!trackId || !isTrackFreeForTitle(trackId, start, dur)) {
            console.warn("addTitleClip: track", trackId, "is not a free video track at", start)
            return ""
        }
        var body = (text === undefined || text === null || text === "") ? "Title" : text
        var clipId = "title_" + Date.now() + "_" + Math.floor(Math.random() * 10000)

        beginUndoableEdit()
        clipsModel.append({
            clipId: clipId,
            trackId: trackId,
            itemName: body.substring(0, 24),
            itemPath: "",
            startTime: start,
            durationSeconds: dur,
            hasVideo: true,
            hasAudio: false,
            sourceOffset: 0,
            hasTransition: false,
            transitionDuration: 0,
            transitionType: "",
            transitionCutOffset: 0,
            transitionOriginalBId: "",
            transitionOriginalStartB: 0,
            transitionAudioTrimA: 0,
            linkGroupId: "", linkedClipId: "", isLinked: false,
            sourceItemId: "", waveformPath: "",
            effects: "",
            clipKind: "title",
            titleParams: Backend.defaultTitleParams(body),
            mediaMissing: false
        })
        selectOnly(clipId)
        if (updateTimelineEngine) updateTimelineEngine()
        Qt.callLater(checkAllClipNeighbors)
        Backend.logOperation("title_add", { clipId: clipId, trackId: trackId, startTime: start })
        commitUndoableEdit("Add title")
        return clipId
    }

    // Builds one fresh effect-stack entry from an EffectBrowserPanel
    // preset. A fresh id is generated per CALL (not reused across
    // clips in applyPresetToClips() below) - ids are addressed per-
    // clip (EffectInspectorPanel/EffectKeyframeEditor look an effect
    // up by id WITHIN one clip's own stack), but giving two different
    // clips' stacks an effect with the identical id is a pointless
    // latent trap to avoid for free.
    function makeEffectEntry(preset) {
        var params = {}
        for (var k in preset.params) params[k] = preset.params[k]
        return { id: "fx_" + Date.now() + "_" + Math.floor(Math.random() * 10000),
                 type: preset.type, enabled: true, params: params }
    }

    // "video" or "audio" (same vocabulary as getTrackType()) - "" if
    // the clip no longer exists. Used to keep an effect preset off a
    // track type it can't actually run on (ClipEffects.cpp's video
    // top-effects/GstFramePositioner properties simply don't exist on
    // an audio track's GESAudioUriSource, and vice versa for "volume" -
    // this isn't a UI nicety, a mismatched apply would fail inside GES).
    function clipMediaType(clipId) {
        var row = findClipRowById(clipId)
        if (row < 0) return ""
        return getTrackType(clipsModel.get(row).trackId)
    }

    // Whether at least one of clipIds matches preset.mediaType - used
    // to enable/disable the "+" button without needing to actually
    // attempt (and filter) an apply first.
    function hasCompatibleTarget(clipIds, mediaType) {
        if (!clipIds) return false
        for (var i = 0; i < clipIds.length; i++) {
            if (clipMediaType(clipIds[i]) === mediaType) return true
        }
        return false
    }

    // Drop target is AUTHORITATIVE: the user physically pointed at a
    // clip, so that always wins over an unrelated earlier selection.
    // Dropping onto a clip that's part of the CURRENT selection honours
    // the whole selection (the user's actual request: drag onto one of
    // several selected clips -> applies to all of them); dropping onto
    // anything else applies to just that one clip and retargets the
    // selection to it, so the selection border always matches what
    // just received the effect - never silently diverging from it.
    function applyPresetToClipsFromDrop(preset, dropClipId) {
        // The DropArea itself already refuses to show a "valid drop"
        // highlight for a mismatched clip (see TimelineClip.qml) - this
        // is a second, authoritative check at the actual commit point,
        // not just a UI hint.
        if (preset.mediaType && clipMediaType(dropClipId) !== preset.mediaType) return
        var targets
        if (isClipInSelection(dropClipId)) {
            targets = selectedClipIds.slice()
        } else {
            targets = [dropClipId]
            selectOnly(dropClipId)
        }
        applyPresetToClips(preset, targets)
    }

    // Single entry point for every way an effect preset can be applied
    // to one or more clips (row click, the per-row "+" button, and a
    // drag-and-drop onto a clip) - so those three gestures can never
    // silently diverge in what "add this effect" actually does.
    // clipIds may be a single-element array (the common case) or
    // several, committed as ONE undo step either way.
    function applyPresetToClips(preset, clipIds) {
        if (!clipIds || clipIds.length === 0) return
        // Silently drop any clip whose track type doesn't match the
        // preset (e.g. dragging "Position and Zoom" - video-only - onto
        // an audio clip, or one that's merely part of a mixed-type
        // multi-selection) - see clipMediaType()'s comment for why this
        // is a hard requirement, not a style choice.
        var targets = preset.mediaType
            ? clipIds.filter(function(id) { return clipMediaType(id) === preset.mediaType })
            : clipIds.slice()
        targets = unlockedClipIds(targets)
        if (targets.length === 0) return

        beginUndoableEdit()
        for (var i = 0; i < targets.length; i++) {
            var effects = clipEffects(targets[i])
            effects.push(makeEffectEntry(preset))
            // Push to GES only once, after the last clip in the batch -
            // same pushToEngine=false idiom setClipEffects() already
            // supports for exactly this reason.
            setClipEffects(targets[i], effects, i === targets.length - 1)
        }
        commitUndoableEdit(targets.length > 1
            ? "Add " + preset.name + " to " + targets.length + " clips"
            : "Add " + preset.name)
    }

    function tracksArray() {
        var out = []
        for (var i = 0; i < tracksModel.count; i++) {
            out.push(trackRecord(tracksModel.get(i)))
        }
        return out
    }
    function trackRecord(t) {
        return { trackId: t.trackId, type: t.type, name: t.name || "",
                 disabled: t.disabled || false, hidden: t.hidden || false,
                 muted: t.muted || false, volume: (t.volume !== undefined ? t.volume : 1.0),
                 solo: (t.solo === true), pan: (t.pan !== undefined ? t.pan : 0.0), locked: t.locked || false }
    }

    function serializeTimelineState() {
        return stateText(tracksArray(), clipsArray(), subtitles.tracks, gradeRecords())
    }
    // (subtitles, grade of the timeline: only when there are any, as in the file)
    function stateText(tracks, clips, subs, grades) {
        var o = { tracks: tracks, clips: clips }
        if (subs.length > 0) o.subtitles = subs
        if (grades.length > 0) o.timelineGrade = grades
        return JSON.stringify(o)
    }

    // --- Subtitles ------------------------------------------------------
    property alias subtitles: subtitleStore
    SubtitleStore { id: subtitleStore; timeline: timelineContainer }
    onSelectedClipIdsChanged: if (selectedClipIds.length > 0) subtitleStore.select("", [])
    onSelectedTransitionIdChanged: if (selectedTransitionId !== "") subtitleStore.select("", [])
    // the clips that are heard, with their files: [{ from, to, off, itemId, path, track }]
    function heardClips() {
        var out = [], m = Backend.projectBinModel, muted = []
        for (var t = 0; t < tracksModel.count; t++) muted.push(effectiveAudioMuted(t))
        for (var i = 0; i < clipsModel.count; i++) {
            var c = clipsModel.get(i), track = trackIndexById[c.trackId]
            if (!c.hasAudio || c.hasVideo || c.clipKind === "title" || c.clipKind === "timeline" || track === undefined || muted[track]) continue
            var id = sourceItemOf(c.clipId)
            var path = id !== "" ? m.data(m.indexFromItemId(id), ProjectBinModel.PathRole) : ""
            path = String(path || "").replace(/^file:\/\//, "")
            if (path) out.push({ from: c.startTime, to: c.startTime + c.durationSeconds, off: c.sourceOffset || 0, speed: c.speed || 1, itemId: id, path: path, track: track, clipId: c.clipId })
        }
        return out.sort(function(a, b) { return a.track - b.track || a.from - b.from })
    }
    // where the part from..to (s) of their file is heard in those clips, on the timeline
    function heardPlaces(clips, from, to) {
        function at(c, s) { return Math.round((c.from + (s - c.off) / c.speed) * 1000) / 1000 }
        return clips.filter(function(c) { return to > c.off && from < c.off + (c.to - c.from) * c.speed }).map(function(c) {
            return { trackId: tracksModel.get(c.track).trackId, start_s: at(c, Math.max(from, c.off)),
                     end_s: at(c, Math.min(to, c.off + (c.to - c.from) * c.speed)), clipId: c.clipId } })
    }
    // the AI tools for subtitles (EditCommands calls one function)
    function subtitleCommand(json) { return JSON.stringify(subtitleStore.command(JSON.parse(json))) }
    TranscriptCommands { id: transcriptCommands; panel: timelineContainer }
    function transcriptCommand(json) { return JSON.stringify(transcriptCommands.run(JSON.parse(json))) }

    // --- Per-track hide (video) / mute (audio) ------------------------
    //
    // Two deliberately SEPARATE flags on two separate rows. A linked A/V
    // pair is a video-only clip row on V<n> plus an audio-only clip row
    // on A<n>, and each row lives on its own GES layer, so hiding V1
    // leaves A1 playing and muting A1 leaves V1 on screen. Nothing here
    // consults getPairTrackId()/getCorrespondingAudioTrack() on purpose -
    // that pairing is for drag/drop routing, not for playback state.
    //
    // Both go through the engine's live layer-activation path (no
    // setClips() rebuild), so they can be toggled during playback.
    function setTrackHidden(trackIndex, hidden) {
        if (trackIndex < 0 || trackIndex >= tracksModel.count) return
        var t = tracksModel.get(trackIndex)
        if (t.type !== "video") return
        if ((t.hidden === true) === hidden) return
        beginUndoableEdit()
        tracksModel.setProperty(trackIndex, "hidden", hidden)
        if (timelineEngine) timelineEngine.setTrackVideoHidden(t.trackId, hidden)
        commitUndoableEdit((hidden ? "Hide track " : "Show track ") + t.trackId)
    }

    function anyAudioSolo() {
        for (var i = 0; i < tracksModel.count; i++) {
            var t = tracksModel.get(i)
            if (t.type === "audio" && t.solo === true) return true
        }
        return false
    }
    // What the engine and the render must treat as muted.
    function effectiveAudioMuted(trackIndex) {
        // Delegates can re-evaluate this while the model is being cleared
        // (project load / undo), when the old index no longer exists.
        if (trackIndex === undefined || trackIndex < 0 || trackIndex >= tracksModel.count) return false
        var t = tracksModel.get(trackIndex)
        if (!t || t.type !== "audio") return false
        if (t.muted === true) return true
        return anyAudioSolo() && t.solo !== true
    }
    // One list for TimelineEngine.setTrackStates(): hide/mute(effective)/volume.
    function trackStatesForEngine() {
        var states = []
        for (var i = 0; i < tracksModel.count; i++) {
            var t = tracksModel.get(i)
            states.push({
                trackId: t.trackId,
                hidden: t.type === "video" && t.hidden === true,
                muted: effectiveAudioMuted(i),
                volume: (t.type === "audio" && t.volume !== undefined) ? t.volume : 1.0,
                pan: (t.type === "audio" && t.pan !== undefined) ? t.pan : 0.0
            })
        }
        return states
    }
    function setTrackSolo(trackIndex, solo) {
        if (trackIndex < 0 || trackIndex >= tracksModel.count) return
        var t = tracksModel.get(trackIndex)
        if (t.type !== "audio") return
        if ((t.solo === true) === solo) return
        beginUndoableEdit()
        tracksModel.setProperty(trackIndex, "solo", solo)
        if (timelineEngine) timelineEngine.setTrackStates(trackStatesForEngine())
        commitUndoableEdit((solo ? "Solo track " : "Unsolo track ") + t.trackId)
    }

    function setTrackMuted(trackIndex, muted) {
        if (trackIndex < 0 || trackIndex >= tracksModel.count) return
        var t = tracksModel.get(trackIndex)
        if (t.type !== "audio") return
        if ((t.muted === true) === muted) return
        beginUndoableEdit()
        tracksModel.setProperty(trackIndex, "muted", muted)
        if (timelineEngine) timelineEngine.setTrackStates(trackStatesForEngine())
        commitUndoableEdit((muted ? "Mute track " : "Unmute track ") + t.trackId)
    }

    function setMasterVolume(volume) {
        masterVolume = Math.max(0, Math.min(4, volume))
        if (timelineEngine) timelineEngine.setMasterVolume(masterVolume)
    }

    function trackVolumeOf(trackId) {
        var i = trackIndexById[trackId]
        if (i === undefined || i < 0 || i >= tracksModel.count) return 1.0
        var v = tracksModel.get(i).volume
        return (v === undefined) ? 1.0 : v
    }

    function trackPanOf(trackId) {
        var i = trackIndexById[trackId]
        if (i === undefined || i < 0 || i >= tracksModel.count) return 0.0
        var p = tracksModel.get(i).pan
        return (p === undefined) ? 0.0 : p
    }

    // live=true: while the pan slider is dragged - engine only, no undo
    // entry. live=false: final value - stored in the model, undoable.
    function setTrackPan(trackIndex, pan, live) {
        if (trackIndex < 0 || trackIndex >= tracksModel.count) return
        var t = tracksModel.get(trackIndex)
        if (t.type !== "audio") return
        pan = Math.max(-1, Math.min(1, pan))
        if (live) {
            if (timelineEngine) timelineEngine.setTrackPan(t.trackId, pan)
            return
        }
        if (Math.abs((t.pan === undefined ? 0.0 : t.pan) - pan) < 0.0005) {
            if (timelineEngine) timelineEngine.setTrackPan(t.trackId, pan)
            return
        }
        beginUndoableEdit()
        tracksModel.setProperty(trackIndex, "pan", pan)
        if (timelineEngine) timelineEngine.setTrackPan(t.trackId, pan)
        commitUndoableEdit("Pan of track " + t.trackId)
    }

    // live=true: called continuously while the fader is dragged - engine only,
    // no undo entry. live=false: final value - stored in the model, undoable.
    function setTrackVolume(trackIndex, volume, live) {
        if (trackIndex < 0 || trackIndex >= tracksModel.count) return
        var t = tracksModel.get(trackIndex)
        if (t.type !== "audio") return
        volume = Math.max(0, Math.min(4, volume))
        if (live) {
            if (timelineEngine) timelineEngine.setTrackVolume(t.trackId, volume)
            return
        }
        if (Math.abs((t.volume === undefined ? 1.0 : t.volume) - volume) < 0.0005) {
            if (timelineEngine) timelineEngine.setTrackVolume(t.trackId, volume)
            return
        }
        beginUndoableEdit()
        tracksModel.setProperty(trackIndex, "volume", volume)
        if (timelineEngine) timelineEngine.setTrackVolume(t.trackId, volume)
        commitUndoableEdit("Volume of track " + t.trackId)
    }

    // True when this track's clips must be left out of a RENDER. Hide/
    // mute are NOT preview-only here: they behave as in Kdenlive/Premiere
    // and exclude the track from the exported file too (see
    // main.qml's getTimelineClipsForRender()).
    function isTrackSilenced(trackId) {
        var i = trackIndexById[trackId]
        if (i === undefined || i < 0 || i >= tracksModel.count) return false
        var t = tracksModel.get(i)
        return t.type === "video" ? (t.hidden === true) : effectiveAudioMuted(i)
    }

    function beginUndoableEdit() {
        return undoHistory.begin(undoHistory.depth === 0 ? serializeTimelineState() : "")
    }

    // Entry point for MOUSE GESTURES only (clip drag, trim handles). A
    // gesture start can never be legitimately nested inside another edit,
    // so a non-zero depth here is always leaked state from a gesture
    // whose release/cancel handler never ran (e.g. a modal Window
    // stealing the grab). Self-heal rather than silently swallowing every
    // later edit for the rest of the session.
    function beginUndoableGesture() {
        if (undoHistory.depth !== 0) {
            console.warn("undo: stale edit scope (depth", undoHistory.depth, ") - resetting")
            undoHistory.resetScope()
        }
        return beginUndoableEdit()
    }

    // For a USER edit that is not a mouse gesture of its own (keyframe
    // editor commits): same self-heal as beginUndoableGesture(), without
    // opening a scope - so the edit that follows is the outermost one and
    // really pushes its history entry instead of nesting in a leaked scope.
    function healStaleUndoScope() {
        if (undoHistory.depth !== 0) {
            console.warn("undo: stale edit scope (depth", undoHistory.depth, ") - resetting")
            undoHistory.resetScope()
        }
    }

    // Inner scopes (delete -> removeTransition) only decrement the depth;
    // the outermost one pushes the entry and clears redo (UndoStack.cpp).
    function commitUndoableEdit(label) {
        undoHistory.commit(label || "", undoHistory.depth === 1 ? serializeTimelineState() : "")
    }

    function abortUndoableEdit() {
        undoHistory.abort()
    }

    // Emitted before undo / redo run: a staged edit (Colour tab Qualifier /
    // Window values, ColourStaticStore) is written first, so it is undone too.
    signal aboutToUndoRedo()

    // after every undo / redo: what was taken back or done again (main.qml shows it)
    signal historyStepped(string text)
    function steppedText(steps, label) {
        return (steps < 0 ? "Undo: " : "Redo: ") + (Math.abs(steps) === 1 ? label : Math.abs(steps) + " steps")
    }

    function undo() { stepHistory(-1) }
    function redo() { stepHistory(1) }

    // steps < 0: undo that many, > 0: redo that many - with ONE rebuild. The
    // History window jumps with it. false = nothing changed.
    function stepHistory(steps) {
        aboutToUndoRedo()
        if (undoBusy || steps === 0 || (steps < 0 ? undoCount < -steps : redoCount < steps)) return false
        var store = workspace.timelineStore, imp = store.importStepIn(steps)
        if (imp) {              // the steps before it first; it takes the timeline away / brings it back
            if (imp.before !== 0 && !stepHistory(imp.before)) return false
            var why = steps < 0 ? store.undoImport(imp.group) : store.redoImport(imp.group)
            if (why !== "") { showTimelineNotice(why); return false }
            Backend.logOperation(steps < 0 ? "undo" : "redo", { label: imp.label, steps: 1, undoLeft: undoCount, redoLeft: redoCount })
            historyStepped(steppedText(steps, imp.label))
            return true
        }
        var label = steps < 0 ? undoHistory.undoLabel : undoHistory.redoLabel
        var target = undoHistory.stateAfter(serializeTimelineState(), steps)
        if (target === "") return false
        var bin = store.binStepsIn(steps)
        // the other timelines changed by the same step go along
        var group = store.planGroupStep(steps)
        if (group.reason !== "") { showTimelineNotice(group.reason); return false }
        var putBack = store.applyGroupStep(group.parts)
        if (!bin.only && !restoreTimelineState(target, undoHistory.settingsAfter(steps))) { putBack(); return false }   // stacks left intact
        undoHistory.move(steps)
        for (var g = 0; g < group.parts.length; g++) undoHistory.moveStored(group.parts[g].id, group.parts[g].steps)
        var left = store.stepBinMoves(bin.moves, steps < 0)
        if (left !== "") showTimelineNotice(left)
        Backend.logOperation(steps < 0 ? "undo" : "redo",
                             { label: label, steps: Math.abs(steps), undoLeft: undoCount, redoLeft: redoCount })
        historyStepped(steppedText(steps, label))
        return true
    }

    // Called from EditingWorkspace.resetTimeline() - covers both New
    // Project and project load (loadProjectJSON -> resetTimeline).
    // Undoing across a project switch would restore the previous
    // project's clips into the new one - every timeline's history goes.
    function clearUndoHistory() {
        clipClipboard.clear()          // another project: its clips are not ours
        undoHistory.clearAll()
    }

    // Save As only. Each clip row carries an ABSOLUTE waveformPath
    // (CacheManager::getWaveformPath() = cacheDir + "/" + relPath), and
    // EditingWorkspace.getProjectJSON() serializes it verbatim - so after
    // the project's folder changes, those paths still point into the OLD
    // project's .cache. Rewrites the prefix in place.
    //
    // Also rewrites the undo/redo SNAPSHOT strings rather than clearing the
    // stacks: clipsArray() includes waveformPath, so an undo taken after a
    // Save As would otherwise reintroduce an old-cache path. A prefix
    // substitution preserves stack depth, order and labels exactly - this
    // is the same document, only its storage moved.
    function rebaseWaveformPaths(oldCacheDir, newCacheDir) {
        if (!oldCacheDir || !newCacheDir || oldCacheDir === newCacheDir) return

        var n = 0
        for (var i = 0; i < clipsModel.count; i++) {
            var wf = clipsModel.get(i).waveformPath || ""
            if (wf.indexOf(oldCacheDir) === 0) {
                clipsModel.setProperty(i, "waveformPath",
                                       newCacheDir + wf.substring(oldCacheDir.length))
                n++
            }
        }

        undoHistory.rewriteSnapshots(function(state) {
            return state.split(oldCacheDir).join(newCacheDir)
        })

        console.log("rebaseWaveformPaths:", n, "clip(s) rebased to", newCacheDir)
    }

    // Missing-media relink: `oldToNew` is a JS Map of plain local old path ->
    // plain local new path. Re-points every clip row (itemPath of any
    // spelling - plain or file:// URL - that normalises to a key) and
    // rewrites the undo/redo SNAPSHOT strings the same way
    // rebaseWaveformPaths() does, so an undo/redo never brings an old path
    // back. The other timelines' stored clips are re-pointed too. This is not
    // an undo step itself. Returns {live, stored}: the number of clips changed
    // on the active timeline / on the others.
    function relinkSourcePaths(oldToNew) {
        if (!oldToNew || oldToNew.size === 0) return { live: 0, stored: 0 }
        var n = 0
        // Every spelling of an old path that may appear (rows or snapshots) ->
        // the new plain path.
        var spellings = new Map()
        oldToNew.forEach(function(newPath, oldPath) {
            spellings.set(oldPath, newPath)
            spellings.set("file://" + oldPath, newPath)
            spellings.set(encodeURI("file://" + oldPath), newPath)
        })
        for (var i = 0; i < clipsModel.count; i++) {
            var raw = clipsModel.get(i).itemPath || ""
            if (raw === "") continue
            var plain = Backend.mediaAvailability.localPath(raw)
            if (oldToNew.has(plain)) {
                spellings.set(raw, oldToNew.get(plain))
                clipsModel.setProperty(i, "itemPath", oldToNew.get(plain))
                n++
            }
        }
        var stored = workspace.timelineStore.relinkStoredClips(oldToNew, spellings)
        // One regex over the exact quoted JSON tokens (quotes included, so
        // /a/x.mp4 never rewrites inside "/a/x.mp4.bak").
        var tokens = []
        var tokenMap = new Map()
        spellings.forEach(function(newPath, oldSpelling) {
            var tok = JSON.stringify(oldSpelling)
            tokens.push(tok.replace(/[.*+?^${}()|[\]\\]/g, "\\$&"))
            tokenMap.set(tok, JSON.stringify(newPath))
        })
        var re = new RegExp(tokens.join("|"), "g")
        function rewrite(str) {
            return str.replace(re, function(m) { return tokenMap.get(m) })
        }
        undoHistory.rewriteSnapshots(rewrite)
        if (n > 0) undoHistory.bumpRevision()
        console.log("relinkSourcePaths:", n, "clip(s) relinked,", stored, "on other timelines")
        return { live: n, stored: stored }
    }

    // Restore for undo/redo only - deliberately NOT loadProjectJSON()'s
    // path (that one also stops playback/seeks to 0, drives a loading
    // dialog, and restores view state like zoom - all wrong for undo).
    // Reuses only the {tracks, clips} serialization SHAPE.
    // Drops selection entries (primary, multi-select set, range anchor)
    // whose clipId no longer exists in clipsModel. Selection is view
    // state, never snapshotted, so anything that removes clip rows
    // outside the normal delete path (undo/redo restore, track deletion)
    // has to prune it explicitly.
    function pruneStaleSelection() {
        if (selectedClipId !== "" && findClipRowById(selectedClipId) < 0) selectedClipId = ""
        var prunedSelection = []
        for (var psi = 0; psi < selectedClipIds.length; psi++) {
            if (findClipRowById(selectedClipIds[psi]) >= 0) prunedSelection.push(selectedClipIds[psi])
        }
        selectedClipIds = prunedSelection
        if (selectionAnchorClipId !== "" && findClipRowById(selectionAnchorClipId) < 0) selectionAnchorClipId = ""
    }

    // settingsJson: the timeline settings of a "Change timeline size" step
    // ("" = the step does not touch them). They are set first, so the one
    // setClips() below rebuilds with the right canvas.
    function restoreTimelineState(snapshotString, settingsJson) {
        var data
        try { data = JSON.parse(snapshotString) }
        catch (e) { console.error("undo: corrupt snapshot -", e); return false }
        if (!data || !data.clips || !data.tracks) { console.error("undo: snapshot missing arrays"); return false }

        undoRestoreInProgress = true
        try {
            if (settingsJson) workspace.timelineStore.restoreActiveSettings(JSON.parse(settingsJson))
            subtitleStore.setRecords(data.subtitles)
            setGradeRecords(data.timelineGrade)
            // only the subtitles or the grade of the timeline differ: the picture and the clips stay as they are
            if (!settingsJson && JSON.stringify(tracksArray()) === JSON.stringify(data.tracks.map(trackRecord))
                    && JSON.stringify(clipsArray()) === JSON.stringify(data.clips.map(clipRecord))) return true

            // TRACKS - only touch the model when it actually differs, so
            // the overwhelming majority of edits (clip-only) keep every
            // track-header delegate alive (rename TextInput binding,
            // tracksContentList.currentIndex, etc).
            if (JSON.stringify(tracksArray()) !== JSON.stringify(data.tracks)) {
                tracksModel.clear()
                for (var t = 0; t < data.tracks.length; t++) {
                    var tr = data.tracks[t]
                    tracksModel.append({
                        trackId: tr.trackId, type: tr.type, name: tr.name || "",
                        disabled: tr.disabled || false, hidden: tr.hidden || false,
                        muted: tr.muted || false, volume: (tr.volume !== undefined ? tr.volume : 1.0),
                        solo: (tr.solo === true), pan: (tr.pan !== undefined ? tr.pan : 0.0), locked: tr.locked || false
                    })
                }
                // tracksModel.onCountChanged -> rebuildTrackIndex() does
                // NOT fire when the row count happens to be unchanged
                // (e.g. undoing a delete-track+add-track pair) - call it
                // unconditionally here.
                rebuildTrackIndex()
                lockRevision++
            }

            // CLIPS - always wholesale. clear() destroys every
            // TimelineClip/TimelineTransition delegate, the appends
            // create fresh rows; DelegateModel's "win" group then needs
            // the refilter below to give them delegates again.
            clipsModel.clear()
            for (var i = 0; i < data.clips.length; i++) {
                var c = data.clips[i]
                clipsModel.append({
                    clipId: c.clipId, trackId: c.trackId,
                    itemName: c.itemName, itemPath: c.itemPath,
                    startTime: c.startTime, durationSeconds: c.durationSeconds,
                    sourceOffset: c.sourceOffset || 0, speed: c.speed || 1,
                    hasVideo: c.hasVideo || false, hasAudio: c.hasAudio || false,
                    hasTransition: c.hasTransition || false,
                    transitionDuration: c.transitionDuration || 0,
                    transitionType: c.transitionType || "",
                    transitionBorder: c.transitionBorder || 0,
                    transitionInvert: c.transitionInvert || false,
                    transitionCutOffset: c.transitionCutOffset !== undefined ? c.transitionCutOffset : (c.transitionDuration || 0) / 2.0,
                    transitionOriginalBId: c.transitionOriginalBId || "",
                    transitionOriginalStartB: c.transitionOriginalStartB || 0,
                    transitionAudioTrimA: c.transitionAudioTrimA || 0,
                    linkGroupId: c.linkGroupId || "", linkedClipId: c.linkedClipId || "",
                    isLinked: c.isLinked || false,
                    sourceItemId: c.sourceItemId || "",
                    // a known path is asked again: the step may be older than the project's folder
                    waveformPath: (c.waveformPath && c.sourceItemId && Backend.cacheManager
                                   && Backend.cacheManager.getWaveformPath(c.sourceItemId)) || c.waveformPath || "",
                    effects: c.effects || "",
                    clipKind: c.clipKind || "", titleParams: c.titleParams || "",
                    timelineRef: c.timelineRef || "", nestedLength: c.nestedLength || 0, nestedCut: c.nestedCut || 0
                })
            }

            // SELECTION is view state, NOT snapshotted - but it can now
            // point at a clipId that no longer exists (undoing a split
            // reinstates the pre-split id and drops both fragment ids).
            pruneStaleSelection()

            // the Effect Stack and its keyframe editors read the rows anew
            effectsRevision++

            // Index + window refilter - same sequence loadProjectJSON()
            // relies on: rebuild the per-track index, let the window
            // refilter create delegates for the new rows, then have each
            // delegate re-derive its overlap/trim-handle state.
            checkAllClipNeighbors()

            // Push to GES. Safe to call with a commit/async op in flight -
            // setClips() snapshots and replays only the newest list.
            if (updateTimelineEngine) updateTimelineEngine()
        } finally {
            undoRestoreInProgress = false
        }
        return true
    }

    function deleteSelectedClip() {
        if (subtitleStore.selected.length > 0) {
            var t = subtitleStore.track(subtitleStore.selectedTrack)
            if (t && t.locked) lockedNotice(subtitleStore.title(t))
            else subtitleStore.removeLines(subtitleStore.selectedTrack, subtitleStore.selected)
            return
        }
        if (selectedClipId === "") return
        Backend.logOperation("clip_delete_pressed", { clipId: selectedClipId })
        deleteClipById(selectedClipId, true)
    }

    // Body of deleteSelectedClip(), for any clip id (Q/W delete a split
    // fragment that is not the selection). Removes the clip and its
    // linked partner, closes the gap when ripple is on, clears the
    // selection. Returns false (nothing changed, no undo scope opened)
    // if the clip does not exist. pushToEngine === false skips the final
    // engine rebuild (caller does it).
    function deleteClipById(clipId, pushToEngine) {
        return deleteClipsById([clipId], pushToEngine)
    }

    // Batch form (Q/W remove one fragment per cut track in ONE pass):
    // all transitions are undone first, then all clips removed, then ONE
    // ripple pass closes every gap. Sequential single deletes could not do
    // that once the ripple follows linked partners: the first delete would
    // already move audio on a track whose own gap the second delete then
    // measures from the shifted state.
    // opts (optional, EditCommands' delete_clips): {ripple, rippleAllTracks}
    // override the toolbar's ripple modes for this one call; omitted
    // fields fall back to rippleEditEnabled / rippleAllTracks.
    function deleteClipsById(clipIds, pushToEngine, opts) {
        var rippleOn = (opts && opts.ripple !== undefined) ? (opts.ripple === true) : rippleEditEnabled
        var rippleAll = (opts && opts.rippleAllTracks !== undefined) ? (opts.rippleAllTracks === true) : rippleAllTracks
        clipIds = unlockedClipIds(clipIds.filter(function(id) { return findClipRowById(id) >= 0 }))
        var any = false
        for (var q = 0; q < clipIds.length; q++) {
            if (findClipRowById(clipIds[q]) >= 0) { any = true; break }
        }
        if (!any) return false
        beginUndoableEdit()

        // If a clip being deleted (or its linked partner) is on either
        // side of a transition, the transition's mark goes first. Nothing
        // moves for that: the surviving neighbour keeps its place and its in
        // and out points, only the overlap ends with the clip.
        for (var q2 = 0; q2 < clipIds.length; q2++) {
            var startIndex = findClipRowById(clipIds[q2])
            if (startIndex < 0) continue
            var startClip = clipsModel.get(startIndex)
            var idsToDetach = [startClip.clipId]
            if (startClip.isLinked && startClip.linkedClipId) idsToDetach.push(startClip.linkedClipId)

            for (var d = 0; d < idsToDetach.length; d++) {
                var detachId = idsToDetach[d]
                // This clip IS the transition's A side
                for (var a = 0; a < clipsModel.count; a++) {
                    var ac = clipsModel.get(a)
                    if (ac.clipId === detachId && ac.hasTransition) {
                        clearTransitionMark(a)
                        break
                    }
                }
                // This clip is the transition's B side (referenced by some A)
                for (var b = 0; b < clipsModel.count; b++) {
                    var bc = clipsModel.get(b)
                    if (bc.hasTransition && bc.transitionOriginalBId === detachId) {
                        clearTransitionMark(b)
                        break
                    }
                }
            }
        }

        // Each removed clip's track and place, before removing it - needed
        // below to close the gap it leaves.
        var rippleTargets = []
        // (where the clip before it ends, when a transition overlapped them)
        function gapOf(c) {
            var from = c.startTime, end = c.startTime + c.durationSeconds
            for (var i = 0; i < clipsModel.count; i++) {
                var o = clipsModel.get(i), oEnd = o.startTime + o.durationSeconds
                if (o.trackId === c.trackId && o.clipId !== c.clipId && o.startTime < c.startTime && oEnd > from) from = Math.min(oEnd, end)
            }
            return { trackId: c.trackId, startTime: from, duration: end - from }
        }
        for (var q3 = 0; q3 < clipIds.length; q3++) {
            var clipIndex = findClipRowById(clipIds[q3])
            if (clipIndex < 0) continue   // already removed as a partner
            var clipToDelete = clipsModel.get(clipIndex)
            var linkedClipId = clipToDelete.isLinked ? clipToDelete.linkedClipId : null
            rippleTargets.push(gapOf(clipToDelete))
            Backend.logOperation("clip_delete_commit", {
                clipId: clipToDelete.clipId, trackId: clipToDelete.trackId,
                startTime: clipToDelete.startTime, linkedClipId: linkedClipId || ""
            })
            if (linkedClipId) {
                var j = findClipRowById(linkedClipId)
                if (j >= 0) {
                    var linkedClip = clipsModel.get(j)
                    rippleTargets.push(gapOf(linkedClip))
                    clipsModel.remove(j)
                }
            }
            clipsModel.remove(findClipRowById(clipIds[q3]))
        }
        selectOnly("")

        if (rippleOn && rippleAll && rippleTargets.length > 0) {
            var blocked = rippleCloseGapAllTracks(rippleTargets[0])
            if (blocked !== "") {
                showTimelineNotice("All-tracks ripple blocked: " + blocked + " Nothing was changed.")
                Backend.logOperation("ripple_all_tracks_blocked", { reason: blocked })
                // Roll the WHOLE edit back (incl. the transitions removed
                // above). Only the outermost scope owns the snapshot: a
                // nested caller (trimToPlayhead) gets "blocked" and rolls
                // back its own, larger edit (the split) itself.
                if (undoDepth === 1) {
                    var snap = undoHistory.pendingBefore
                    abortUndoableEdit()
                    restoreTimelineState(snap)
                    return false
                }
                abortUndoableEdit()
                return "blocked"
            }
        } else if (rippleOn) {
            // Each target closes the ACTUAL gap on its own track - the
            // distance to the next clip there - rather than the deleted
            // clip's duration (those differ whenever something shifted
            // clips around, e.g. a now-undone transition). Every following
            // clip on a target track moves by the sum of the gaps before
            // it; the LINKED PARTNER of each moved clip that is not itself
            // on a target track moves by the same amount (deleting a
            // video-only clip used to leave the following clips' audio
            // behind - A/V desync). Each clip is shifted exactly once.
            var deltaById = new Map()
            for (var k = 0; k < rippleTargets.length; k++) {
                var t = rippleTargets[k]
                var nextStart = -1
                for (var m = 0; m < clipsModel.count; m++) {
                    var mc = clipsModel.get(m)
                    if (mc.trackId === t.trackId && mc.startTime > t.startTime) {
                        if (nextStart < 0 || mc.startTime < nextStart) nextStart = mc.startTime
                    }
                }
                if (nextStart < 0) continue   // nothing follows on this track
                var gap = nextStart - t.startTime
                var pinned = Infinity   // a locked pair stays, and what follows it
                for (var pn = 0; pn < clipsModel.count; pn++) {
                    var pc = clipsModel.get(pn)
                    if (pc.trackId === t.trackId && pc.startTime > t.startTime && isClipLocked(pc.clipId))
                        pinned = Math.min(pinned, pc.startTime)
                }
                for (var f = 0; f < clipsModel.count; f++) {
                    var fc = clipsModel.get(f)
                    if (fc.trackId === t.trackId && fc.startTime > t.startTime && fc.startTime < pinned)
                        deltaById.set(fc.clipId, (deltaById.has(fc.clipId) ? deltaById.get(fc.clipId) : 0) - gap)
                }
            }
            var partnerDelta = new Map()
            for (var r = 0; r < clipsModel.count; r++) {
                var rc = clipsModel.get(r)
                if (!deltaById.has(rc.clipId) || !rc.isLinked || !rc.linkedClipId) continue
                if (!deltaById.has(rc.linkedClipId) && !partnerDelta.has(rc.linkedClipId))
                    partnerDelta.set(rc.linkedClipId, deltaById.get(rc.clipId))
            }
            for (var w = 0; w < clipsModel.count; w++) {
                var wc = clipsModel.get(w)
                var dl = deltaById.has(wc.clipId) ? deltaById.get(wc.clipId)
                       : (partnerDelta.has(wc.clipId) ? partnerDelta.get(wc.clipId) : 0)
                if (dl !== 0) clipsModel.setProperty(w, "startTime", wc.startTime + dl)
            }
        }

        if (pushToEngine !== false && updateTimelineEngine) updateTimelineEngine()
        Qt.callLater(checkAllClipNeighbors)
        commitUndoableEdit("Delete clip")
        return true
    }

    // All-tracks ripple for a delete whose primary removed clip was at
    // t.startTime on t.trackId. The gap is the distance to the next clip
    // on that track (or the removed clip's own length when nothing follows
    // there); every clip on every UNLOCKED track starting at or after the
    // end of that gap moves left by it, once. Clips that end before the
    // edit point, or start at/before it and run past it (a music bed),
    // stay. Returns ""
    // after applying it, or a reason (and changes nothing) when it would
    // break something: a clip starting inside the removed range, a moved
    // clip landing on a clip that stays, or a linked pair split by a lock.
    function rippleCloseGapAllTracks(t) {
        var eps = 1e-4
        var E = t.startTime
        var nextStart = -1
        for (var i = 0; i < clipsModel.count; i++) {
            var c0 = clipsModel.get(i)
            if (c0.trackId === t.trackId && c0.startTime > E + 1e-9 && (nextStart < 0 || c0.startTime < nextStart))
                nextStart = c0.startTime
        }
        var g = nextStart >= 0 ? nextStart - E : (t.duration || 0)
        if (!(g > 1e-9)) return ""
        var move = new Map()
        for (var j = 0; j < clipsModel.count; j++) {
            var c = clipsModel.get(j)
            if (c.startTime < E + eps && c.startTime + c.durationSeconds > E + eps)
                continue                                        // spans (or starts at) the edit point: stays
            if (c.startTime < E - eps) continue                 // entirely before: stays
            if (isClipLocked(c.clipId)) continue                // locked (pair): never moves
            if (c.startTime < E + g - eps)
                return "\"" + c.itemName + "\" on " + c.trackId + " starts inside the removed range."
            move.set(c.clipId, true)
        }
        for (var k = 0; k < clipsModel.count; k++) {
            var m = clipsModel.get(k)
            if (!move.has(m.clipId) || !m.isLinked || !m.linkedClipId) continue
            if (findClipRowById(m.linkedClipId) >= 0 && !move.has(m.linkedClipId))
                return "\"" + m.itemName + "\" would lose sync with its linked clip (locked track?)."
        }
        for (var a = 0; a < clipsModel.count; a++) {
            var mc = clipsModel.get(a)
            if (!move.has(mc.clipId)) continue
            var ns = mc.startTime - g, ne = ns + mc.durationSeconds
            for (var b = 0; b < clipsModel.count; b++) {
                var x = clipsModel.get(b)
                if (x.trackId !== mc.trackId || move.has(x.clipId)) continue
                if (ns < x.startTime + x.durationSeconds - eps && ne > x.startTime + eps)
                    return "\"" + mc.itemName + "\" on " + mc.trackId + " would overlap \"" + x.itemName + "\"."
            }
        }
        for (var w = 0; w < clipsModel.count; w++) {
            var wc = clipsModel.get(w)
            if (move.has(wc.clipId)) clipsModel.setProperty(w, "startTime", wc.startTime - g)
        }
        return ""
    }

    // Returns the [start, end] time range (seconds) of clip c's crossfade
    // overlap with a neighboring clip, or null if it isn't part of one.
    // Covers both directions: c fading OUT into the next clip (c itself
    // has hasTransition), and c fading IN from the previous clip (some
    // other clip on the same track has hasTransition pointing at c via
    // transitionOriginalBId).
    function clipTransitionZone(c) {
        if (c.hasTransition && c.transitionDuration > 0) {
            var zEnd = c.startTime + c.durationSeconds
            return { start: zEnd - c.transitionDuration, end: zEnd }
        }
        var incomingDur = incomingTransDurById[c.clipId]
        if (incomingDur && incomingDur > 0) {
            return { start: c.startTime, end: c.startTime + incomingDur }
        }
        return null
    }

    // Some other clip may fade OUT into the clip identified by oldId
    // (recorded via that other clip's transitionOriginalBId pointing at
    // oldId). Splitting always keeps the original startTime on the LEFT
    // fragment (the original row gets renamed to newId, a new row is
    // appended for the right fragment) - so if oldId is still the target
    // of an incoming transition, redirect that reference to newId,
    // otherwise incomingTransDurById/clipTransitionZone silently go
    // stale for the renamed clip (dissolve indicator + trim-handle
    // suppression disappear even though GES's own overlap is untouched).
    function relinkIncomingTransitionRef(oldId, newId) {
        if (oldId === newId) return
        for (var m = 0; m < clipsModel.count; m++) {
            var rc = clipsModel.get(m)
            if (rc.hasTransition && rc.transitionOriginalBId === oldId) {
                clipsModel.setProperty(m, "transitionOriginalBId", newId)
            }
        }
    }

    // Finds the video clip (if any) the playhead currently sits inside,
    // for showing "how far into this clip" alongside the absolute
    // timecode (ProjectMonitor.qml). Prefers video tracks since that's
    // what's actually visible in the monitor; if several video tracks
    // overlap at this position, returns the first match in model order
    // (no defined priority - good enough for the common single-video
    // case, picture-in-picture just shows one of them).
    function clipAtPlayhead(playheadSeconds) {
        for (var i = 0; i < clipsModel.count; i++) {
            var c = clipsModel.get(i)
            if (!c.trackId || c.trackId.charAt(0) !== "V") continue
            if (playheadSeconds >= c.startTime && playheadSeconds < c.startTime + c.durationSeconds) {
                return { startTime: c.startTime, durationSeconds: c.durationSeconds }
            }
        }
        return null
    }

    // === CUT TARGETS AT THE PLAYHEAD (shared by S, Q, W and D) ===
    // The playhead position is an integer number of ms (TimelineEngine
    // position is qint64 ms), while clip edges are float seconds that need
    // not fall on a whole ms (imported/dragged clips). A playhead that is
    // less than 1 ms from a clip edge is therefore treated as being AT that
    // edge: no split there (it would only create a sub-ms sliver), and the
    // clip starting within that 1 ms counts as the clip under the playhead.
    // Edges created by a split are whole ms (position / 1000), so for them
    // this is identical to the plain strict comparison.
    readonly property real cutEdgeEpsSec: 0.001

    function isTrackLocked(trackId) {
        var i = getTrackIndexFromId(trackId)
        var t = i >= 0 ? tracksModel.get(i) : null   // stale index while the tracks are reloaded
        return !!t && t.locked === true
    }

    // === TRACK LOCK ===
    // Nothing on a locked track may be edited: every writer below asks first.
    // A linked pair is never edited on one half only, so a clip counts as
    // locked when its partner's track is. lockRevision: bindings read it.
    property int lockRevision: 0

    // The clips that may not be edited, for BINDINGS (clips, buttons, menus):
    // made once per change (each of them asking lockedTrackOfClip() would scan the whole
    // model, again for every clip added).
    readonly property var lockedTrackIds: {
        var tracks = new Set()
        if (lockRevision < 0) return tracks
        for (var t = 0; t < tracksModel.count; t++)
            if (tracksModel.get(t).locked === true) tracks.add(tracksModel.get(t).trackId)
        return tracks
    }
    readonly property var lockedClipIds: {
        var ids = new Set(), tracks = lockedTrackIds
        if (!tracks.size) return ids
        for (var i = 0; i < clipsModel.count; i++) {
            var c = clipsModel.get(i)
            if (!tracks.has(c.trackId)) continue
            ids.add(c.clipId)
            if (c.isLinked && c.linkedClipId) ids.add(c.linkedClipId)
        }
        return ids
    }

    // "" or the locked track that keeps this clip from being edited.
    function lockedTrackOfClip(clipId) {
        var row = findClipRowById(clipId)
        if (row < 0) return ""
        var c = clipsModel.get(row)
        if (isTrackLocked(c.trackId)) return c.trackId
        if (c.isLinked && c.linkedClipId) {
            var lr = findClipRowById(c.linkedClipId)
            if (lr >= 0 && isTrackLocked(clipsModel.get(lr).trackId)) return clipsModel.get(lr).trackId
        }
        return ""
    }
    function isClipLocked(clipId) { return lockedTrackOfClip(clipId) !== "" }
    function lockedNotice(trackId) { showTimelineNotice("Track " + trackId + " is locked.") }
    // Both: true = refused (the notice is shown).
    function refuseLockedTrack(trackId) {
        if (!isTrackLocked(trackId)) return false
        lockedNotice(trackId)
        return true
    }
    function refuseLockedClip(clipId) {
        var t = lockedTrackOfClip(clipId)
        if (t === "") return false
        lockedNotice(t)
        return true
    }
    // The clips of a multi-clip operation that may be edited; all of them
    // locked = empty, with the notice.
    function unlockedClipIds(clipIds) {
        var out = (clipIds || []).filter(function(id) { return !isClipLocked(id) })
        if (!out.length && clipIds && clipIds.length) refuseLockedClip(clipIds[0])
        return out
    }

    // Locks / unlocks a track together with every track its clips are linked
    // to, as one undo step.
    function setTrackLocked(trackId, locked) {
        var ids = linkedTrackClosure(trackId)
        var rows = ids.map(getTrackIndexFromId).filter(function(r) {
            return (tracksModel.get(r).locked === true) !== locked
        })
        if (!rows.length) return false
        beginUndoableEdit()
        for (var i = 0; i < rows.length; i++) tracksModel.setProperty(rows[i], "locked", locked)
        lockRevision++
        Backend.logOperation("track_lock", { trackId: trackId, trackIds: ids, locked: locked })
        commitUndoableEdit((locked ? "Lock track " : "Unlock track ") + trackId)
        return true
    }

    function renameTrack(trackId, name) {
        var row = getTrackIndexFromId(trackId)
        if (row < 0 || (tracksModel.get(row).name || "") === name) return
        beginUndoableEdit()
        tracksModel.setProperty(row, "name", name)
        commitUndoableEdit("Rename track")
    }

    // === MOVE AND TRIM BY NUMBERS (the AI tools; the mouse has its own, live, way) ===
    // Both: "" = done (one undo step), else why not and nothing is changed.
    //
    // The first clip starts at `start`; the others, the linked halves and the clips
    // tied by transitions keep their distance to it. trackId: the first clip's new
    // track, the others go as many tracks of their kind further ("" = they stay).
    function moveClips(clipIds, start, trackId) {
        var all = clipsArray(), byId = new Map(), ids = new Set(), fps = projectFps()
        all.forEach(function(c) { byId.set(c.clipId, c) })
        clipIds.forEach(function(id) { if (!ids.has(id)) buildTransitionGroup(id).forEach(function(x) { ids.add(x) }) })
        var first = byId.get(clipIds[0]), delta = start - first.startTime, to = new Map(), why = ""
        var kind = getTrackType(first.trackId)
        var order = function(type) { return tracksArray().filter(function(t) { return t.type === type }).map(function(t) { return t.trackId }) }
        var steps = 0
        if (trackId && trackId !== first.trackId) {
            if (getTrackType(trackId) !== kind) return "Clip " + first.clipId + " is on " + kind + " track " + first.trackId + "; " + trackId + " is another kind."
            steps = order(kind).indexOf(trackId) - order(kind).indexOf(first.trackId)
        }
        ids.forEach(function(id) {
            var c = byId.get(id), type = getTrackType(c.trackId)
            if (why !== "" || steps === 0) { to.set(id, c.trackId); return }
            var pair = c.isLinked && ids.has(c.linkedClipId) ? byId.get(c.linkedClipId) : null
            var lead = type === kind || !pair ? c : pair                // the other half follows by its track's number
            if (getTrackType(lead.trackId) !== kind) { to.set(id, c.trackId); return }
            var tracks = order(kind), there = tracks[tracks.indexOf(lead.trackId) + steps]
            if (there !== undefined && lead !== c) there = order(type).filter(function(t) { return t.substring(1) === there.substring(1) })[0]
            if (there === undefined) why = "There is no track for clip " + id + " there."
            else to.set(id, there)
        })
        if (why !== "") return why
        to.forEach(function(t, id) {
            if (isTrackLocked(t)) why = "Track " + t + " is locked."
            if (isClipLocked(id)) why = "Track " + lockedTrackOfClip(id) + " is locked."
        })
        if (why !== "") return why
        var pieces = function(d) {
            return Array.from(ids).map(function(id) { var c = byId.get(id); return { trackId: to.get(id), start: c.startTime + d, end: c.startTime + d + c.durationSeconds, id: id } })
        }
        var others = all.filter(function(c) { return !ids.has(c.clipId) })
        delta += Planner.snapOffset(pieces(delta), others, 0.5 / fps)
        var there = pieces(delta)
        for (var i = 0; i < there.length; i++) {
            if (there[i].start < -1e-6) return "Clip " + there[i].id + " would start before the timeline."
            for (var j = 0; j < others.length; j++)
                if (!Planner.allFit([there[i]], [others[j]]))
                    return "Clip " + others[j].clipId + " is in the way of " + there[i].id + " on " + there[i].trackId
                           + " (" + others[j].startTime.toFixed(3) + " - " + (others[j].startTime + others[j].durationSeconds).toFixed(3) + " s)."
        }
        if (Math.abs(delta) < 1e-6 && steps === 0) return ""
        var shifts = new Map()
        ids.forEach(function(id) { shifts.set(id, delta) })
        beginUndoableEdit()
        clipClipboard.applyShifts({ shifts: shifts })
        ids.forEach(function(id) { clipsModel.setProperty(findClipRowById(id), "trackId", to.get(id)) })
        if (updateTimelineEngine) updateTimelineEngine()
        Qt.callLater(checkAllClipNeighbors)
        commitUndoableEdit(clipIds.length > 1 ? "Move clips" : "Move clip")
        return ""
    }

    // side: "start" / "end"; t: the timeline second where that edge goes; the linked half
    // is trimmed too. ripple: the clip keeps its place and what is behind it follows its new end.
    function trimClipTo(clipId, side, t, ripple) {
        var all = clipsArray(), c = all.find(function(x) { return x.clipId === clipId }), fps = projectFps()
        var both = all.filter(function(x) { return x.clipId === clipId || (c.isLinked && x.clipId === c.linkedClipId) })
        var atStart = side === "start", d = atStart ? c.startTime - t : t - c.startTime - c.durationSeconds       // + = longer
        if (Math.abs(d) < 1e-6) return ""
        for (var i = 0; i < both.length; i++) {
            var x = both[i], sp = x.speed || 1, len = sourceLengthOf(x)
            if (isTrackLocked(x.trackId)) return "Track " + x.trackId + " is locked."
            if (atStart ? all.some(function(o) { return o.hasTransition && o.transitionOriginalBId === x.clipId }) : x.hasTransition)
                return "There is a transition at the " + side + " of clip " + x.clipId + ": remove it first."
            if (x.durationSeconds + d < 1 / fps - 1e-6) return "The clip would be shorter than a frame."
            if (len === Infinity) continue                              // a title or a picture
            if (atStart && x.sourceOffset - d * sp < -0.5 / fps)
                return "The source begins " + (x.sourceOffset / sp).toFixed(3) + " s before the clip's start, no more."
            if (!atStart && len > 0 && x.sourceOffset + (x.durationSeconds + d) * sp > len + 0.5 / fps)
                return "The source ends " + Math.max(0, (len - x.sourceOffset) / sp - x.durationSeconds).toFixed(3) + " s after the clip's end."
        }
        var changes = new Map()
        if (atStart && !ripple) {
            both.forEach(function(x) { changes.set(x.clipId, { start: x.startTime - d, duration: x.durationSeconds + d }) })
            var ids = both.map(function(x) { return x.clipId })
            var others = all.filter(function(o) { return ids.indexOf(o.clipId) < 0 && !both.some(function(x) { return x.hasTransition && x.transitionOriginalBId === o.clipId }) })
            for (var k = 0; k < both.length; k++) {
                var n = changes.get(both[k].clipId)
                if (n.start < -1e-6) return "The clip would start before the timeline."
                if (!Planner.allFit([{ trackId: both[k].trackId, start: n.start, end: n.start + n.duration }], others)) return "Another clip is in the way."
            }
        } else {
            var deltas = new Map()
            both.forEach(function(x) { deltas.set(x.clipId, d) })
            var locked = tracksArray().filter(function(q) { return q.locked }).map(function(q) { return q.trackId })
            var r = Planner.changeLengths(all, deltas, !ripple ? "off" : rippleAllTracks ? "all" : "track", locked, fps)
            if (!r.ok) return "Not possible: " + r.reason + "."
            changes = r.changes
        }
        beginUndoableEdit()
        if (atStart) both.forEach(function(x) { clipsModel.setProperty(findClipRowById(x.clipId), "sourceOffset", Math.max(0, x.sourceOffset - d * (x.speed || 1))) })
        writeClipSpans(changes)
        if (updateTimelineEngine) updateTimelineEngine()
        Qt.callLater(checkAllClipNeighbors)
        commitUndoableEdit("Trim clip")
        return ""
    }
    // changes: Map clipId -> {start, duration}
    function writeClipSpans(changes) {
        changes.forEach(function(ch, id) {
            var row = findClipRowById(id), c = clipsModel.get(row), start = c.startTime, dur = c.durationSeconds
            // the cut of a transition goes with the clip's end
            if (c.hasTransition && c.transitionOriginalStartB)
                clipsModel.setProperty(row, "transitionOriginalStartB", c.transitionOriginalStartB + ch.start + ch.duration - start - dur)
            clipsModel.setProperty(row, "startTime", ch.start)
            clipsModel.setProperty(row, "durationSeconds", ch.duration)
        })
    }

    // Playhead strictly inside clip c (not at/within 1 ms of either edge).
    function playheadInsideClip(c, t) {
        var eps = cutEdgeEpsSec - 1e-9
        return (t - c.startTime) >= eps && (c.startTime + c.durationSeconds - t) >= eps
    }

    // Row of the clip under the playhead on trackId, or -1. strict=false:
    // start <= t < end (a clip starting less than cutEdgeEpsSec after t
    // counts as under it); strict=true: playhead strictly inside
    // (playheadInsideClip). Two clips can overlap on one track only inside
    // a transition; the earlier-starting one is returned.
    function clipRowUnderPlayheadOnTrack(trackId, t, strict) {
        var eps = cutEdgeEpsSec - 1e-9
        var best = -1
        for (var i = 0; i < clipsModel.count; i++) {
            var c = clipsModel.get(i)
            if (c.trackId !== trackId) continue
            var under = strict ? playheadInsideClip(c, t)
                               : ((c.startTime - t) < eps && (c.startTime + c.durationSeconds - t) >= eps)
            if (!under) continue
            if (best < 0 || c.startTime < clipsModel.get(best).startTime) best = i
        }
        return best
    }

    // The clip at `row` plus its linked partner (if the playhead is inside
    // the partner too), as split's [{index, data}] list. With skipLocked,
    // a pair touching a locked track yields [] (never cut one half only).
    function clipPairTargets(row, t, skipLocked) {
        var c = clipsModel.get(row)
        if (skipLocked && isClipLocked(c.clipId)) return []
        var res = [{ index: row, data: c }]
        if (c.isLinked && c.linkedClipId) {
            var lr = findClipRowById(c.linkedClipId)
            if (lr >= 0) {
                var l = clipsModel.get(lr)
                if (playheadInsideClip(l, t)) {
                    res.push({ index: lr, data: l })
                }
            }
        }
        return res
    }

    // Which clips S / Q / W act on at playhead time t (seconds).
    //  - Split One: the clip the playhead is strictly inside on the ACTIVE
    //    track (+ its linked partner). Nothing if the active track is
    //    locked or has no such clip.
    //  - Split All: every clip the playhead is inside, on every track.
    // skipLocked (Q/W) additionally drops clips on locked tracks, and a
    // linked pair whose partner is on a locked track.
    // Returns {targets: [{index, data}], primaryId} - primaryId is the clip
    // whose remaining fragment Q/W select afterwards.
    // Read-only target resolution for EditCommands' split / trim-to-playhead
    // (nothing changes, no dialog). t < 0 = the playhead. opts:
    //   {viewState: true, skipLocked}  exactly resolveCutTargets(t, skipLocked)
    //                                  (active track / Split All mode, as S/Q/W)
    //   {allTracks: true}              every clip t is inside (= Split All)
    //   {trackId}                      the clip t is inside on that track
    //                                  + its partner (= Split One on trackId)
    //   {clipIds: [...]}               those clips (each + partner) that t
    //                                  is inside
    // Returns {t, targets: [{index, data}], primaryId, lockedTrackId,
    // blockedClipId}: lockedTrackId = the requested track is locked (no
    // targets); blockedClipId = a target's transition zone contains t
    // (splitClipTargets() would refuse and show its dialog).
    function cutTargetsFor(t, opts) {
        if (t === undefined || t === null || t < 0)
            t = timelineEngine ? timelineEngine.position / 1000.0 : 0
        opts = opts || {}
        var res = { targets: [], primaryId: "" }
        var lockedTrackId = ""
        if (opts.viewState) {
            if (!splitAllTracksMode) lockedTrackId = lockedCutTrack(t)
            res = resolveCutTargets(t, opts.skipLocked === true)
        } else if (opts.allTracks) {
            var skipped = ""
            for (var i = 0; i < clipsModel.count; i++) {
                if (!playheadInsideClip(clipsModel.get(i), t)) continue
                var lt = lockedTrackOfClip(clipsModel.get(i).clipId)
                if (lt !== "") skipped = lt
                else res.targets.push({ index: i, data: clipsModel.get(i) })
            }
            if (!res.targets.length) lockedTrackId = skipped
            if (res.targets.length > 0) res.primaryId = res.targets[0].data.clipId
        } else if (opts.trackId !== undefined) {
            if (isTrackLocked(opts.trackId)) {
                lockedTrackId = opts.trackId
            } else {
                var row = clipRowUnderPlayheadOnTrack(opts.trackId, t, true)
                if (row >= 0) {
                    res.primaryId = clipsModel.get(row).clipId
                    res.targets = clipPairTargets(row, t, false)
                    lockedTrackId = lockedTrackOfClip(res.primaryId)
                }
            }
        } else if (opts.clipIds) {
            var seen = {}
            for (var k = 0; k < opts.clipIds.length; k++) {
                var r = findClipRowById(opts.clipIds[k])
                if (r < 0 || !playheadInsideClip(clipsModel.get(r), t)) continue
                if (isClipLocked(opts.clipIds[k])) { lockedTrackId = lockedTrackOfClip(opts.clipIds[k]); continue }
                var pair = clipPairTargets(r, t, false)
                for (var p = 0; p < pair.length; p++) {
                    if (seen[pair[p].index]) continue
                    seen[pair[p].index] = true
                    res.targets.push(pair[p])
                }
                if (res.primaryId === "") res.primaryId = clipsModel.get(r).clipId
            }
        }
        var blockedClipId = ""
        for (var z = 0; z < res.targets.length && blockedClipId === ""; z++) {
            var zone = clipTransitionZone(res.targets[z].data)
            if (zone && t > zone.start && t < zone.end) blockedClipId = res.targets[z].data.clipId
        }
        return { t: t, targets: res.targets, primaryId: res.primaryId,
                 lockedTrackId: lockedTrackId, blockedClipId: blockedClipId }
    }

    // "" or the lock that keeps S / Q / W (Split One) from cutting at t.
    function lockedCutTrack(t) {
        if (isTrackLocked(activeTrackId)) return activeTrackId
        var row = clipRowUnderPlayheadOnTrack(activeTrackId, t, true)
        return row < 0 ? "" : lockedTrackOfClip(clipsModel.get(row).clipId)
    }

    function resolveCutTargets(t, skipLocked) {
        var out = { targets: [], primaryId: "" }
        if (splitAllTracksMode) {
            for (var i = 0; i < clipsModel.count; i++) {
                var c = clipsModel.get(i)
                if (!playheadInsideClip(c, t)) continue
                if (skipLocked && isClipLocked(c.clipId)) continue
                out.targets.push({ index: i, data: c })
            }
            // Primary = the selection (or its partner) if it is cut, else
            // the active track's clip if it is cut, else the first target.
            var selRow = selectedClipId ? findClipRowById(selectedClipId) : -1
            var selPartner = selRow >= 0 ? (clipsModel.get(selRow).linkedClipId || "") : ""
            var actRow = clipRowUnderPlayheadOnTrack(activeTrackId, t, true)
            var prefer = [selectedClipId, selPartner, actRow >= 0 ? clipsModel.get(actRow).clipId : ""]
            for (var p = 0; p < prefer.length && out.primaryId === ""; p++) {
                if (!prefer[p]) continue
                for (var k = 0; k < out.targets.length; k++) {
                    if (out.targets[k].data.clipId === prefer[p]) { out.primaryId = prefer[p]; break }
                }
            }
            if (out.primaryId === "" && out.targets.length > 0) out.primaryId = out.targets[0].data.clipId
            return out
        }
        if (isTrackLocked(activeTrackId)) return out
        var row = clipRowUnderPlayheadOnTrack(activeTrackId, t, true)
        if (row < 0) return out
        out.primaryId = clipsModel.get(row).clipId
        out.targets = clipPairTargets(row, t, skipLocked)
        return out
    }

    // === ACTIVE TRACK ===
    // Exactly one track is "active" (marker on its header). It decides
    // what S (Split One), Q and W cut. View state: not in undo snapshots,
    // not saved. Separate from tracksContentList.currentIndex, the
    // header-click "current track" the toolbar's "- Del" removes.
    property string activeTrackId: "V1"

    function defaultActiveTrackId() {
        if (getTrackIndexFromId("V1") >= 0) return "V1"
        return tracksModel.count > 0 ? tracksModel.get(0).trackId : ""
    }

    // Called (deferred) from rebuildTrackIndex(): a deleted/unknown active
    // track falls back to the default.
    function ensureActiveTrack() {
        if (activeTrackId === "" || getTrackIndexFromId(activeTrackId) < 0)
            activeTrackId = defaultActiveTrackId()
    }

    function resetActiveTrack() {
        activeTrackId = ""
        ensureActiveTrack()
    }

    function setActiveTrack(trackId) {
        if (getTrackIndexFromId(trackId) < 0) return
        activeTrackId = trackId
    }

    // Scrolls the track rows (content and headers together) so row idx is
    // fully visible.
    function ensureTrackRowVisible(idx) {
        if (idx < 0) return
        var viewH = tracksContentFlickable.height - horizontalScrollBar.height
        if (viewH <= 0) return
        var y0 = idx * trackHeight
        var y1 = y0 + trackHeight - 1
        var cy = tracksContentFlickable.contentY
        if (y0 < cy) cy = y0
        else if (y1 > cy + viewH) cy = y1 - viewH
        cy = Math.max(0, Math.min(cy, tracksContentFlickable.contentHeight - viewH))
        if (cy !== tracksContentFlickable.contentY) tracksContentFlickable.contentY = cy
        if (tracksHeadersList.contentY !== cy) tracksHeadersList.contentY = cy
    }

    // Up / Down: active track one row up (-1) / down (+1) in the displayed
    // order, stopping at the ends. Also selects the clip under the playhead
    // on the new track (as a click would), if there is one.
    function moveActiveTrack(dir) {
        var idx = getTrackIndexFromId(activeTrackId)
        if (idx < 0) { ensureActiveTrack(); idx = getTrackIndexFromId(activeTrackId) }
        var n = Math.max(0, Math.min(tracksModel.count - 1, idx + dir))
        if (n === idx || n < 0) return
        activeTrackId = tracksModel.get(n).trackId
        ensureTrackRowVisible(n)
        if (timelineEngine) {
            var row = clipRowUnderPlayheadOnTrack(activeTrackId, timelineEngine.position / 1000.0, false)
            if (row >= 0) selectOnly(clipsModel.get(row).clipId)
        }
    }

    // D: select the clip under the playhead on the active track (same
    // selection call as a plain mouse click). No clip: nothing happens.
    function selectClipAtPlayhead() {
        if (!timelineEngine) return
        var t = timelineEngine.position / 1000.0
        var row = clipRowUnderPlayheadOnTrack(activeTrackId, t, false)
        if (row < 0) return
        var id = clipsModel.get(row).clipId
        Backend.logOperation("clip_select_at_playhead", { playheadSeconds: t, trackId: activeTrackId, clipId: id })
        selectOnly(id)
    }

    function splitAtPlayhead() {
        if (!timelineEngine) return
        var playheadSeconds = timelineEngine.position / 1000.0
        if (subtitleStore.selected.length > 0) {        // a selected subtitle is what is meant
            for (var k = 0; k < subtitleStore.selected.length; k++)
                if (subtitleStore.split(subtitleStore.selectedTrack, subtitleStore.selected[k], playheadSeconds)) return
            showTimelineNotice("The playhead is not inside the selected subtitle.")
            return
        }

        // 1. Megkeressük a split-elhető klipeket
        var res = resolveCutTargets(playheadSeconds, true)
        if (res.targets.length === 0) {
            var locked = splitAllTracksMode ? "" : lockedCutTrack(playheadSeconds)
            if (locked !== "") lockedNotice(locked)
            console.log("Nothing to split at playhead")
            return
        }
        splitClipTargets(res.targets, playheadSeconds, true)
    }

    // Effects JSON of one fragment of a cut clip. Every effect (static
    // params and keyframes) is copied verbatim: keyframe times are in clip
    // MEDIA time (see clipTiming()), so they stay on the same source frames
    // whatever the fragment's sourceOffset is, and effect ids only need to
    // be unique within one clip (ClipEffects::findEffectById is per clip).
    // The one exception is "fade" (Fade from/to Black): its params are
    // durations anchored at the clip's own start/end, so the fade-in stays
    // on the left fragment only and the fade-out on the right one only
    // (otherwise the cut itself would fade to/from black). An entry whose
    // two durations are both gone is dropped. rightSide selects the fragment.
    function splitEffectsJson(raw, rightSide) {
        if (!raw || raw === "[]") return raw || ""
        var arr
        try { arr = JSON.parse(raw) } catch (e) { return raw }
        var changed = false
        var out = []
        for (var i = 0; i < arr.length; i++) {
            var fx = arr[i]
            if (fx && fx.type === "fade" && fx.params) {
                changed = true
                if (rightSide) delete fx.params["in"]; else delete fx.params["out"]
                if (!(Number(fx.params["in"]) > 0) && !(Number(fx.params["out"]) > 0)) continue
            }
            out.push(fx)
        }
        return changed ? JSON.stringify(out) : raw
    }

    // Splits every clip in clipsToSplit ([{index, data}], e.g. from
    // resolveCutTargets()) at playheadSeconds. Returns null if blocked
    // (playhead in a transition zone - nothing changed, no undo entry),
    // else [{origId, leftId, rightId}] for every row that was cut.
    // pushToEngine === false skips the engine rebuild (caller does it).
    // keepFades=true (Q/W trim) copies the effects verbatim to the right
    // fragment and leaves the left one untouched; the default (S split)
    // moves a "fade" effect's fade-in to the left fragment and its
    // fade-out to the right one, see splitEffectsJson().
    function splitClipTargets(clipsToSplit, playheadSeconds, pushToEngine, keepFades) {
        var fragments = []
        clipsToSplit = clipsToSplit.filter(function(x) { return !isClipLocked(x.data.clipId) })
        if (!clipsToSplit.length) return fragments

        Backend.logOperation("clip_split_pressed", {
            playheadSeconds: playheadSeconds, clipCount: clipsToSplit.length,
            splitAllTracksMode: splitAllTracksMode, selectedClipId: selectedClipId
        })

        // Splitting inside a transition's crossfade zone is ambiguous
        // (there's no single correct way to "cut a dissolve in half") and
        // the old behavior silently left a corrupt state: the split clip's
        // hasTransition flag got cleared, but the actual GES-side overlap
        // (which is what really drives the auto-transition crossfade, not
        // our hasTransition bookkeeping) was untouched - so the dissolve
        // kept rendering while the UI lost track of it and clip positions
        // went wrong. Block the split entirely instead and tell the user
        // to remove the transition first.
        for (var zi = 0; zi < clipsToSplit.length; zi++) {
            var zone = clipTransitionZone(clipsToSplit[zi].data)
            if (zone && playheadSeconds > zone.start && playheadSeconds < zone.end) {
                splitBlockedWindow.present()
                return null
            }
        }

        // 2. Csoportosítjuk linkelt párokba és feldolgozzuk
        beginUndoableEdit()
        var processedClipIds = {}  // Nyilvántartjuk, hogy melyik klipet már feldolgoztuk

        for (var j = 0; j < clipsToSplit.length; j++) {
            var cd = clipsToSplit[j].data
            // clipsModel.get() returns a live reference, not a snapshot -
            // cd.clipId would read back whatever setProperty() below just
            // wrote (the NEW leftClipId), not the true pre-split id, if
            // read after those calls. Capture it now, before anything
            // mutates this row, so the debug log below records the real
            // original->new mapping.
            var origCdClipId = cd.clipId

            // Ha már feldolgoztuk (mert a linked párja miatt már splitteltük), akkor skip
            if (processedClipIds[cd.clipId]) continue

            // EXACTLY the same live-reference trap as origCdClipId above,
            // and the reason the first attempt at preserving the dissolve
            // across a split silently did nothing: the left fragment's
            // hasTransition gets explicitly cleared further down, BEFORE
            // the append() literal for the right fragment is evaluated -
            // so reading cd.hasTransition inside that literal always read
            // back the already-cleared `false`, and every "preserve"
            // ternary collapsed to the cleared arm. Snapshot the whole
            // outgoing-transition tuple here, before any setProperty()
            // touches this row, and build the right fragment from these
            // locals only.
            var origHasTransition = (cd.hasTransition === true)
            var origTransitionDuration = cd.transitionDuration || 0
            var origTransitionType = cd.transitionType || ""
            var origTransitionBorder = cd.transitionBorder || 0
            var origTransitionInvert = cd.transitionInvert || false
            var origTransitionCutOffset = cd.transitionCutOffset !== undefined ? cd.transitionCutOffset : origTransitionDuration / 2.0
            var origTransitionOriginalBId = cd.transitionOriginalBId || ""
            var origTransitionOriginalStartB = cd.transitionOriginalStartB || 0
            var origTransitionAudioTrimA = cd.transitionAudioTrimA || 0
            // Same live-reference trap: the effects string must be read
            // before the first setProperty() on this row.
            var origEffectsStr = cd.effects || ""

            var firstPartDuration = playheadSeconds - cd.startTime
            var secondPartDuration = (cd.startTime + cd.durationSeconds) - playheadSeconds

            // Új clipId-k generálása
            var timestamp = Date.now() + j
            var leftClipId = "clip_" + timestamp + "_left"
            var rightClipId = "clip_" + timestamp + "_right"

            // Ha linkelt klip van, megkeressük
            var linkedClipModelIndex = -1  // clipsModel-ben való index
            var linkedClipData = null
            if (cd.isLinked && cd.linkedClipId) {
                for (var k = 0; k < clipsToSplit.length; k++) {
                    if (clipsToSplit[k].data.clipId === cd.linkedClipId) {
                        linkedClipModelIndex = clipsToSplit[k].index  // JAVÍTVA: model index!
                        linkedClipData = clipsToSplit[k].data
                        break
                    }
                }
            }
            // Same reasoning as origCdClipId above - capture before any
            // setProperty() mutates this row.
            var origLinkedClipId = linkedClipData ? linkedClipData.clipId : ""
            var origLinkedHasTransition = linkedClipData ? (linkedClipData.hasTransition === true) : false
            var origLinkedTransitionDuration = linkedClipData ? (linkedClipData.transitionDuration || 0) : 0
            var origLinkedTransitionType = linkedClipData ? (linkedClipData.transitionType || "") : ""
            var origLinkedTransitionBorder = linkedClipData ? (linkedClipData.transitionBorder || 0) : 0
            var origLinkedTransitionInvert = linkedClipData ? (linkedClipData.transitionInvert || false) : false
            var origLinkedTransitionCutOffset = linkedClipData
                ? (linkedClipData.transitionCutOffset !== undefined ? linkedClipData.transitionCutOffset : origLinkedTransitionDuration / 2.0)
                : 0
            var origLinkedTransitionOriginalBId = linkedClipData ? (linkedClipData.transitionOriginalBId || "") : ""
            var origLinkedTransitionOriginalStartB = linkedClipData ? (linkedClipData.transitionOriginalStartB || 0) : 0
            var origLinkedTransitionAudioTrimA = linkedClipData ? (linkedClipData.transitionAudioTrimA || 0) : 0
            var origLinkedEffectsStr = linkedClipData ? (linkedClipData.effects || "") : ""

            // Ha van linkelt pár, együtt split-eljük
            if (linkedClipData) {
                // Új linkedClipId-k generálása
                var linkedLeftClipId = "clip_" + timestamp + "_linked_left"
                var linkedRightClipId = "clip_" + timestamp + "_linked_right"

                // === AKTUÁLIS KLIP (pl. videó) SPLIT ===
                // Bal rész: eredeti klip módosítása
                clipsModel.setProperty(clipsToSplit[j].index, "durationSeconds", firstPartDuration)
                clipsModel.setProperty(clipsToSplit[j].index, "clipId", leftClipId)
                clipsModel.setProperty(clipsToSplit[j].index, "linkedClipId", linkedLeftClipId)
                clipsModel.setProperty(clipsToSplit[j].index, "hasTransition", false)
                if (!keepFades) {
                    var leftFx = splitEffectsJson(origEffectsStr, false)
                    if (leftFx !== origEffectsStr) clipsModel.setProperty(clipsToSplit[j].index, "effects", leftFx)
                }
                relinkIncomingTransitionRef(origCdClipId, leftClipId)

                // Jobb rész: új klip. Az eredeti klip vége (és ezzel az
                // esetleges kimenő dissolve zónája) mindig ebben a
                // részben marad, ezért a hasTransition-t és a kapcsolódó
                // mezőket NEM nullázzuk, hanem átvesszük az eredetiből -
                // lásd relinkIncomingTransitionRef() fenti kommentjét.
                clipsModel.append({
                    clipId: rightClipId,
                    trackId: cd.trackId,
                    itemName: cd.itemName,
                    itemPath: cd.itemPath,
                    startTime: playheadSeconds,
                    durationSeconds: secondPartDuration,
                    hasVideo: cd.hasVideo,
                    hasAudio: cd.hasAudio,
                    sourceOffset: cd.sourceOffset + firstPartDuration * (cd.speed || 1), speed: cd.speed || 1,
                    hasTransition: origHasTransition,
                    transitionDuration: origHasTransition ? origTransitionDuration : 0,
                    transitionType: origHasTransition ? origTransitionType : "",
                    transitionBorder: origHasTransition ? origTransitionBorder : 0,
                    transitionInvert: origHasTransition ? origTransitionInvert : false,
                    transitionCutOffset: origHasTransition ? origTransitionCutOffset : 0,
                    transitionOriginalBId: origHasTransition ? origTransitionOriginalBId : "",
                    transitionOriginalStartB: origHasTransition ? origTransitionOriginalStartB : 0,
                    transitionAudioTrimA: origHasTransition ? origTransitionAudioTrimA : 0,
                    linkGroupId: cd.linkGroupId || "",
                    linkedClipId: linkedRightClipId,
                    isLinked: true,
                    sourceItemId: cd.sourceItemId || "",
                    waveformPath: cd.waveformPath || "",
                    effects: keepFades ? origEffectsStr : splitEffectsJson(origEffectsStr, true),
                    clipKind: cd.clipKind || "", titleParams: cd.titleParams || "",
                    timelineRef: cd.timelineRef || "", nestedLength: cd.nestedLength || 0, nestedCut: cd.nestedCut || 0
                })

                // === LINKELT KLIP (pl. audio) SPLIT ===
                // Bal rész: eredeti klip módosítása
                clipsModel.setProperty(linkedClipModelIndex, "durationSeconds", firstPartDuration)
                clipsModel.setProperty(linkedClipModelIndex, "clipId", linkedLeftClipId)
                clipsModel.setProperty(linkedClipModelIndex, "linkedClipId", leftClipId)
                clipsModel.setProperty(linkedClipModelIndex, "hasTransition", false)
                if (!keepFades) {
                    var leftLinkedFx = splitEffectsJson(origLinkedEffectsStr, false)
                    if (leftLinkedFx !== origLinkedEffectsStr) clipsModel.setProperty(linkedClipModelIndex, "effects", leftLinkedFx)
                }
                relinkIncomingTransitionRef(origLinkedClipId, linkedLeftClipId)

                // Jobb rész: új klip (ugyanaz az indoklás, mint fent)
                clipsModel.append({
                    clipId: linkedRightClipId,
                    trackId: linkedClipData.trackId,
                    itemName: linkedClipData.itemName,
                    itemPath: linkedClipData.itemPath,
                    startTime: playheadSeconds,
                    durationSeconds: secondPartDuration,
                    hasVideo: linkedClipData.hasVideo,
                    hasAudio: linkedClipData.hasAudio,
                    sourceOffset: linkedClipData.sourceOffset + firstPartDuration * (linkedClipData.speed || 1), speed: linkedClipData.speed || 1,
                    hasTransition: origLinkedHasTransition,
                    transitionDuration: origLinkedHasTransition ? origLinkedTransitionDuration : 0,
                    transitionType: origLinkedHasTransition ? origLinkedTransitionType : "",
                    transitionBorder: origLinkedHasTransition ? origLinkedTransitionBorder : 0,
                    transitionInvert: origLinkedHasTransition ? origLinkedTransitionInvert : false,
                    transitionCutOffset: origLinkedHasTransition ? origLinkedTransitionCutOffset : 0,
                    transitionOriginalBId: origLinkedHasTransition ? origLinkedTransitionOriginalBId : "",
                    transitionOriginalStartB: origLinkedHasTransition ? origLinkedTransitionOriginalStartB : 0,
                    transitionAudioTrimA: origLinkedHasTransition ? origLinkedTransitionAudioTrimA : 0,
                    linkGroupId: linkedClipData.linkGroupId || "",
                    linkedClipId: rightClipId,
                    isLinked: true,
                    sourceItemId: linkedClipData.sourceItemId || "",
                    waveformPath: linkedClipData.waveformPath || "",
                    effects: keepFades ? origLinkedEffectsStr : splitEffectsJson(origLinkedEffectsStr, true),
                    clipKind: linkedClipData.clipKind || "", titleParams: linkedClipData.titleParams || "",
                    timelineRef: linkedClipData.timelineRef || "", nestedLength: linkedClipData.nestedLength || 0, nestedCut: linkedClipData.nestedCut || 0
                })

                // Megjelöljük, hogy mindkét klipet feldolgoztuk
                processedClipIds[cd.clipId] = true
                processedClipIds[linkedClipData.clipId] = true
                fragments.push({ origId: origCdClipId, leftId: leftClipId, rightId: rightClipId })
                fragments.push({ origId: origLinkedClipId, leftId: linkedLeftClipId, rightId: linkedRightClipId })

                Backend.logOperation("clip_split_commit", {
                    originalClipId: origCdClipId, leftClipId: leftClipId, rightClipId: rightClipId,
                    linkedOriginalClipId: origLinkedClipId, linkedLeftClipId: linkedLeftClipId, linkedRightClipId: linkedRightClipId,
                    playheadSeconds: playheadSeconds, trackId: cd.trackId
                })

            } else {
                // Nincs linkelt pár, egyedül split-eljük
                // Bal rész: eredeti klip módosítása
                clipsModel.setProperty(clipsToSplit[j].index, "durationSeconds", firstPartDuration)
                clipsModel.setProperty(clipsToSplit[j].index, "clipId", leftClipId)
                clipsModel.setProperty(clipsToSplit[j].index, "hasTransition", false)
                clipsModel.setProperty(clipsToSplit[j].index, "isLinked", false)
                clipsModel.setProperty(clipsToSplit[j].index, "linkedClipId", "")
                if (!keepFades) {
                    var leftSoloFx = splitEffectsJson(origEffectsStr, false)
                    if (leftSoloFx !== origEffectsStr) clipsModel.setProperty(clipsToSplit[j].index, "effects", leftSoloFx)
                }
                relinkIncomingTransitionRef(origCdClipId, leftClipId)

                // Jobb rész: új klip - a kimenő dissolve zóna (ha volt)
                // mindig ebben a részben marad, lásd fenti indoklás.
                clipsModel.append({
                    clipId: rightClipId,
                    trackId: cd.trackId,
                    itemName: cd.itemName,
                    itemPath: cd.itemPath,
                    startTime: playheadSeconds,
                    durationSeconds: secondPartDuration,
                    hasVideo: cd.hasVideo,
                    hasAudio: cd.hasAudio,
                    sourceOffset: cd.sourceOffset + firstPartDuration * (cd.speed || 1), speed: cd.speed || 1,
                    hasTransition: origHasTransition,
                    transitionDuration: origHasTransition ? origTransitionDuration : 0,
                    transitionType: origHasTransition ? origTransitionType : "",
                    transitionBorder: origHasTransition ? origTransitionBorder : 0,
                    transitionInvert: origHasTransition ? origTransitionInvert : false,
                    transitionCutOffset: origHasTransition ? origTransitionCutOffset : 0,
                    transitionOriginalBId: origHasTransition ? origTransitionOriginalBId : "",
                    transitionOriginalStartB: origHasTransition ? origTransitionOriginalStartB : 0,
                    transitionAudioTrimA: origHasTransition ? origTransitionAudioTrimA : 0,
                    linkGroupId: "",
                    linkedClipId: "",
                    isLinked: false,
                    sourceItemId: cd.sourceItemId || "",
                    waveformPath: cd.waveformPath || "",
                    effects: keepFades ? origEffectsStr : splitEffectsJson(origEffectsStr, true),
                    clipKind: cd.clipKind || "", titleParams: cd.titleParams || "",
                    timelineRef: cd.timelineRef || "", nestedLength: cd.nestedLength || 0, nestedCut: cd.nestedCut || 0
                })

                processedClipIds[cd.clipId] = true
                fragments.push({ origId: origCdClipId, leftId: leftClipId, rightId: rightClipId })

                Backend.logOperation("clip_split_commit", {
                    originalClipId: origCdClipId, leftClipId: leftClipId, rightClipId: rightClipId,
                    playheadSeconds: playheadSeconds, trackId: cd.trackId
                })
            }
        }

        effectsRevision++
        if (pushToEngine !== false && updateTimelineEngine) updateTimelineEngine()
        Qt.callLater(checkAllClipNeighbors)
        commitUndoableEdit("Split clip")
        return fragments
    }

    // Q / W: trim the clip start ("top") / end ("tail") to the playhead.
    // Composed of the existing operations inside ONE undo step: split at
    // the playhead (same targets as S, minus locked tracks), then delete
    // the fragment before (Q) or after (W) the playhead exactly as Delete
    // would (ripple closes the gap per track, transitions undone first).
    function trimStartToPlayhead() { trimToPlayhead(true) }
    function trimEndToPlayhead() { trimToPlayhead(false) }

    function trimToPlayhead(keepRight) {
        if (!timelineEngine) return
        var label = keepRight ? "Trim start to playhead" : "Trim end to playhead"
        var t = timelineEngine.position / 1000.0
        var res = resolveCutTargets(t, true)
        if (res.targets.length === 0) {
            var locked = splitAllTracksMode ? "" : lockedCutTrack(t)
            if (locked !== "") lockedNotice(locked)
            console.log(label + ": no clip to trim at playhead")
            return
        }
        var primaryOrigId = res.primaryId
        Backend.logOperation("clip_trim_to_playhead_pressed", {
            side: keepRight ? "start" : "end", playheadSeconds: t, clipCount: res.targets.length,
            activeTrackId: activeTrackId, splitAllTracksMode: splitAllTracksMode, rippleEditEnabled: rippleEditEnabled
        })

        beginUndoableEdit()
        var frags = splitClipTargets(res.targets, t, false, true)
        if (!frags) { abortUndoableEdit(); return }   // blocked (transition zone)

        var keepId = ""
        var removeIds = []
        for (var f = 0; f < frags.length; f++) {
            var fr = frags[f]
            var kept = keepRight ? fr.rightId : fr.leftId
            removeIds.push(keepRight ? fr.leftId : fr.rightId)
            if (fr.origId === primaryOrigId) keepId = kept
        }
        // One batch (one ripple pass). A linked fragment is removed
        // together with its partner; the partner's own id is then skipped.
        // Primary fragment first: the all-tracks ripple measures its gap there.
        for (var pi = 0; pi < frags.length; pi++) {
            if (frags[pi].origId === primaryOrigId) {
                var pid = keepRight ? frags[pi].leftId : frags[pi].rightId
                removeIds.splice(removeIds.indexOf(pid), 1)
                removeIds.unshift(pid)
                break
            }
        }
        if (deleteClipsById(removeIds, false) === "blocked") {
            var snapT = undoHistory.pendingBefore
            abortUndoableEdit()
            restoreTimelineState(snapT)
            return
        }

        var seekMs = -1
        if (keepRight && rippleEditEnabled && keepId !== "") {
            // The kept fragment moved left to where the removed part
            // started - follow it so the same frame stays under the playhead.
            var kRow = findClipRowById(keepId)
            if (kRow >= 0) seekMs = Math.round(clipsModel.get(kRow).startTime * 1000)
        }
        // Seek BEFORE the rebuild: setClips() re-samples the position for
        // its own post-commit seek. A seek() issued while the rebuilt
        // pipeline is still prerolling was seen to leave a wrong frame on
        // the monitor (engine-side; not changed here).
        if (seekMs >= 0) timelineEngine.seek(seekMs)
        if (updateTimelineEngine) updateTimelineEngine()
        Qt.callLater(checkAllClipNeighbors)
        selectOnly(keepId)

        commitUndoableEdit(label)
        Backend.logOperation("clip_trim_to_playhead_commit", {
            side: keepRight ? "start" : "end", keptClipId: keepId, removedClipIds: removeIds, seekMs: seekMs
        })
    }

    // Ctrl+Left/Right, PageUp/PageDown: previous / next cut point (every clip start
    // and end on all tracks, plus 0). Points closer than half a project
    // frame count as one; "before"/"after" use the same half-frame
    // tolerance so repeated presses step instead of sticking. Seeks to the
    // point rounded to whole ms (the engine position unit); the resulting
    // playhead is within 0.5 ms of the edge, which cutEdgeEpsSec treats as
    // AT the edge (no sliver split, Q/W no-op).
    function cutPointsMs(halfFrameMs) {
        var pts = [0]
        for (var i = 0; i < clipsModel.count; i++) {
            var c = clipsModel.get(i)
            pts.push(c.startTime * 1000, (c.startTime + c.durationSeconds) * 1000)
        }
        pts.sort(function(a, b) { return a - b })
        var out = []
        for (var k = 0; k < pts.length; k++) {
            if (out.length === 0 || pts[k] - out[out.length - 1] > halfFrameMs) out.push(pts[k])
        }
        return out
    }

    function seekToAdjacentCut(direction) {
        if (!timelineEngine) return
        var frameMs = (workspace && workspace.projectFrameMs) ? workspace.projectFrameMs() : 1000 / 30
        var half = frameMs / 2
        var pos = timelineEngine.position
        var pts = cutPointsMs(half)
        var target = -1
        if (direction > 0) {
            for (var i = 0; i < pts.length; i++) {
                if (pts[i] > pos + half) { target = pts[i]; break }
            }
            if (target < 0) return
        } else {
            target = 0
            for (var j = pts.length - 1; j >= 0; j--) {
                if (pts[j] < pos - half) { target = pts[j]; break }
            }
        }
        timelineEngine.seek(Math.round(target))
    }

    function zoomToFit() {
        // contentEndSeconds (refreshed by rebuildClipIndex() on every
        // edit) is exactly the maxEnd this used to rescan clipsModel for.
        var maxEnd = Math.max(10, contentEndSeconds)
        pixelsPerSecond = Math.max(minPixelsPerSecond, Math.min(maxPixelsPerSecond, (tracksContentFlickable.width - 20) / (maxEnd * 1.1)))
        tracksContentFlickable.contentX = 0
    }

    function zoomIn() {
        var centerTime = (tracksContentFlickable.contentX + tracksContentFlickable.width / 2) / pixelsPerSecond
        pixelsPerSecond = Math.min(maxPixelsPerSecond, pixelsPerSecond * 1.25)
        tracksContentFlickable.contentX = Math.max(0, centerTime * pixelsPerSecond - tracksContentFlickable.width / 2)
    }

    function zoomOut() {
        var centerTime = (tracksContentFlickable.contentX + tracksContentFlickable.width / 2) / pixelsPerSecond
        pixelsPerSecond = Math.max(minPixelsPerSecond, pixelsPerSecond / 1.25)
        tracksContentFlickable.contentX = Math.max(0, centerTime * pixelsPerSecond - tracksContentFlickable.width / 2)
    }

    function setZoomLevel(level) {
        var centerTime = (tracksContentFlickable.contentX + tracksContentFlickable.width / 2) / pixelsPerSecond
        pixelsPerSecond = minPixelsPerSecond + (maxPixelsPerSecond - minPixelsPerSecond) * level
        tracksContentFlickable.contentX = Math.max(0, centerTime * pixelsPerSecond - tracksContentFlickable.width / 2)
    }

    // The mouse wheel or two fingers over any part of the timeline (wheel = the ScrollWheel
    // there): scrolls it sideways, Ctrl = zoom.
    function wheelOver(wheel, event) {
        var f = tracksContentFlickable
        if (event.modifiers & Qt.ControlModifier) {
            for (var n = wheel.notches(event); n !== 0; n += n > 0 ? -1 : 1) { if (n > 0) zoomIn(); else zoomOut() }
        } else {
            holdPlayheadFollow()            // (during playback the view would jump back at once)
            f.contentX = Math.max(0, Math.min(f.contentX - wheel.amount(event) * 2, f.contentWidth - f.width))
        }
    }

    // Keeps the playhead marker (TimelinePanel's own red Rectangle +
    // TimelineRuler's twin, both just x-bound to timelineEngine.position -
    // they follow for free once contentX moves) in view - "park and
    // scroll" semantics, same as Kdenlive/Premiere/Resolve: the playhead
    // free-runs until it reaches a parked screen position near the right
    // edge, then from that point on ONLY THE TIMELINE SCROLLS (the
    // playhead's own screen position stays pinned) for as long as
    // playback keeps it at/past that line - a continuous, speed-matched
    // scroll, not a page-jump. A prior iteration used a dead-zone +
    // bigger-landing-margin design instead; that inherently produces a
    // periodic page-jump (the view sits still, then jumps forward by the
    // landing margin's worth of distance) rather than this continuous
    // per-tick tracking - do not reintroduce a two-margin "trigger vs
    // rest" split on this (right) side.
    //
    // No explicit "am I following?" state needed: with parkedX = vw -
    // parkedMargin (the parked line, in content coords once pinned) and
    // target = px - parkedX recomputed fresh every tick, `target <= vx`
    // is EXACTLY equivalent to "the playhead hasn't reached the parked
    // line yet" - so that one comparison alone serves as entry
    // condition, re-entry condition (on resume/after a scrub), AND the
    // jitter guard below, with no separate boolean to keep in sync.
    //
    // During playback this is called straight from the positionChanged
    // handler below (~100Hz, TimelineEngine.cpp's 10ms position timer),
    // i.e. in the SAME event that moves the playhead markers (they are
    // x-bound to timelineEngine.position). Marker and content therefore
    // always move together and the marker stays exactly on the parked
    // line while following. A separate timer would update the content at
    // different moments than the marker and make the marker jitter against
    // the parked line. The function is a handful of float ops, so running
    // it at the position rate is cheap.
    // Last playhead position (ms) the follow logic has seen; -1 = none yet.
    property real lastFollowedPositionMs: -1
    // The user scrolled away by hand during playback: do not pull the view
    // back until the playhead is in it again (or playback is restarted).
    property bool followHeld: false
    function holdPlayheadFollow() {
        followHeld = timelineEngine ? timelineEngine.playing : false
    }
    Connections {
        target: timelineEngine
        function onPlayingChanged() { timelineContainer.followHeld = false }
    }

    function updatePlayheadScroll() {
        if (!timelineEngine) return
        // A clip drag/trim already owns contentX via edgeScrollTimer
        // (see windowAdditiveOnly's own definition) - don't fight it.
        if (windowAdditiveOnly) return
        // The user is actively dragging the playhead cursor on the ruler
        // right now - yanking the view out from under that gesture would
        // be actively hostile, not helpful.
        if (timelineRulerStrip.scrubbing) return

        var vw = tracksContentFlickable.width
        var pps = pixelsPerSecond
        if (vw <= 0 || pps <= 0) return

        var px = (timelineEngine.position / 1000) * pps
        var vx = tracksContentFlickable.contentX
        var maxX = Math.max(0, tracksContentFlickable.contentWidth - vw)

        // Parked line: how far from the right edge the playhead sits
        // once following engages - ~20% of the viewport, floored/capped
        // so it stays sane on a very narrow or very wide panel. Leaves a
        // reasonable amount of upcoming content visible as lookahead,
        // same ballpark as Kdenlive/Premiere/Resolve.
        var parkedMargin = Math.max(80, Math.min(vw * 0.2, 240))
        var parkedX = vw - parkedMargin

        if (followHeld) {
            if (tracksContentFlickable.panning || tracksContentFlickable.flicking) return
            if (px < vx + Math.min(60, vw * 0.1) || px > vx + parkedX) return
            followHeld = false
        }

        // --- Backward recovery (seek/loop/jump going backward) - a
        // one-shot jump back into view. Dead-zone-plus-landing-margin IS
        // the right shape here (unlike the right side): this never
        // repeats every tick during normal forward playback, since
        // reverse playback isn't a thing this app does. ---
        var leftTrigger = Math.min(60, vw * 0.1)
        var leftRest = Math.min(140, vw * 0.25)
        if (px < vx + leftTrigger) {
            var back = Math.max(0, Math.min(px - leftRest, maxX))
            if (Math.abs(back - vx) >= 2) tracksContentFlickable.contentX = back
            return
        }

        // --- Forward: park and scroll, recomputed fresh every tick. ---
        // target <= vx covers THREE cases at once, all correctly handled
        // by just holding contentX still: the playhead hasn't reached
        // the parked line yet (free-running); it has already been
        // reached and position is advancing normally but a tick landed
        // exactly on parkedX; and - the jitter case -
        // timelineEngine.position is dead-reckoned/smoothed (wall clock
        // + pipeline blend, TimelineEngine.cpp) and can wobble backward
        // by a frame or two during otherwise steady forward playback.
        // Under continuous tracking a backward wobble would otherwise
        // move the ENTIRE CLIP CONTENT right by that many pixels while
        // the marker stays pinned - a far more visible lurch than the
        // old marker-only jitter - so this same comparison must run
        // UNGUARDED by any "only correct if the error is big enough"
        // threshold: holding content still for a tick is visually inert,
        // moving it backward is not.
        var target = px - parkedX
        if (target <= vx) return
        tracksContentFlickable.contentX = Math.min(target, maxX)
    }

    // While playing, follow on every position update (see the comment above
    // updatePlayheadScroll()). The branch below it also covers seeks that
    // happen WHILE PAUSED (keyboard nav, "go to start/end", a loop point,
    // a Kdenlive-import jump). Cheap while paused: TimelineEngine's
    // 10ms position timer is stopped then, so positionChanged only fires
    // on an explicit seek() call, not continuously. "Never scroll content
    // backward via the right branch" is also exactly the right paused-
    // seek behavior (stepping back one frame while parked should move
    // the marker, not the content).
    Connections {
        target: timelineEngine
        function onPositionChanged() {
            if (!timelineEngine) return
            // preview_frame (MCP) moves the playhead for a moment to read a
            // frame and puts it back: not a user seek, never scroll for it.
            if (timelineEngine.transientSeek) return
            if (timelineEngine.playing) {
                // Keep the paused-seek filter below current so pausing isn't seen as a move.
                timelineContainer.lastFollowedPositionMs = timelineEngine.position
                timelineContainer.updatePlayheadScroll()
                return
            }
            // Adding/removing a clip rebuilds and commits the GES timeline,
            // and the engine then re-emits positionChanged with an UNCHANGED
            // playhead position (commit restore seek / ASYNC_DONE re-query,
            // possibly off by a sub-frame). That is not a user seek, so don't
            // yank the view back to the playhead - only follow real moves.
            var pos = timelineEngine.position
            var fpsParts = String(Backend.getSetting("project/fps", "30")).split("/")
            var fps = parseFloat(fpsParts[0]) / (fpsParts.length > 1 ? parseFloat(fpsParts[1]) : 1)
            if (!(fps > 0)) fps = 30
            var tol = Math.max(1, 500 / fps) // half a project frame in ms
            var moved = Math.abs(pos - timelineContainer.lastFollowedPositionMs) >= tol
            timelineContainer.lastFollowedPositionMs = pos
            if (moved) timelineContainer.updatePlayheadScroll()
        }
    }

    ListModel {
        id: tracksModel
        ListElement { trackId: "V2"; type: "video"; name: ""; disabled: false; hidden: false; muted: false; volume: 1.0; solo: false; pan: 0.0; locked: false }
        ListElement { trackId: "V1"; type: "video"; name: ""; disabled: false; hidden: false; muted: false; volume: 1.0; solo: false; pan: 0.0; locked: false }
        ListElement { trackId: "A1"; type: "audio"; name: ""; disabled: false; hidden: false; muted: false; volume: 1.0; solo: false; pan: 0.0; locked: false }
        ListElement { trackId: "A2"; type: "audio"; name: ""; disabled: false; hidden: false; muted: false; volume: 1.0; solo: false; pan: 0.0; locked: false }
    }

    // "Automatic (detect from first video)" project profile stores
    // project/width|height|fps as the literal STRING "auto"
    // (ProjectSettingsDialog.qml) - nothing ever resolved that to a real
    // number before now, so every reader (render settings, preview
    // scale, ...) silently fell back to a hardcoded 1920x1080/30fps
    // guess. This resolves it ONCE, the moment the first video clip
    // actually lands on the timeline, and writes back real numbers - a
    // no-op on every call after that (the "!== auto" guard), so it's
    // safe to call from clipsModel.onCountChanged unconditionally
    // (project load, undo/redo, and the add-then-immediately-remove
    // dummy-element dance below all just no-op through the guards).
    function maybeResolveAutoProfile() {
        if (Backend.getSetting("project/width", "auto") !== "auto") return
        var firstVideo = null
        for (var i = 0; i < clipsModel.count; i++) {
            var c = clipsModel.get(i)
            if (!c.hasVideo) continue
            // A title clip has a bin item (its generator entry) but no
            // real media behind it - it can never answer "what is this
            // project's native resolution?", so skip it rather than let
            // it become `firstVideo` and abort the whole resolve.
            if (c.clipKind === "title" || c.clipKind === "timeline") continue
            if (firstVideo === null || c.startTime < firstVideo.startTime) firstVideo = c
        }
        if (!firstVideo || !firstVideo.sourceItemId) return
        var meta = Backend.projectBinModel.getItemMetadata(firstVideo.sourceItemId)
        if (!meta || !meta.resolution) return
        var resMatch = /^(\d+)x(\d+)/.exec(meta.resolution)
        if (!resMatch) return
        Backend.setSetting("project/width", parseInt(resMatch[1]))
        Backend.setSetting("project/height", parseInt(resMatch[2]))
        var fpsMatch = /([\d.]+)/.exec(meta.frameRate || "")
        if (fpsMatch) Backend.setSetting("project/fps", fpsMatch[1])
        // The active timeline's own settings follow (multi-timeline store).
        if (workspace && workspace.timelineStore) workspace.timelineStore.syncActiveProfile()
    }

    ListModel {
        id: clipsModel
        onCountChanged: maybeResolveAutoProfile()
        // Define all roles by creating a dummy element with all properties
        Component.onCompleted: {
            // Add dummy element to establish roles
            clipsModel.append({
                clipId: "",
                trackId: "",
                itemName: "",
                itemPath: "",
                startTime: 0,
                durationSeconds: 0,
                hasVideo: false,
                hasAudio: false,
                sourceOffset: 0,
                hasTransition: false,
                transitionDuration: 0,
                transitionType: "",
                transitionCutOffset: 0,
                transitionOriginalBId: "",
                transitionOriginalStartB: 0,
                transitionAudioTrimA: 0,
                // Link fields - these are critical!
                linkGroupId: "",
                linkedClipId: "",
                isLinked: false,
                // Source tracking
                sourceItemId: "",
                waveformPath: "",
                // Per-clip effects stack (JSON array string) - "" / "[]" = none
                effects: "",
                // "" / "media" = an ordinary file-backed clip (everything
                // that existed before titles). "title" = a generated text
                // clip with NO itemPath at all - see TitleClips.cpp.
                clipKind: "",
                // clipKind "timeline": the inner timeline's id and its length
                // when the clip was made (NestedTimelines.js).
                timelineRef: "",
                nestedLength: 0,
                // where its end was cut, when the inner timeline got shorter than
                // that (PushPlanner.followLengths()); 0 = not
                nestedCut: 0,
                // Title clip parameters, JSON object string ("" = none).
                // Keys are 1:1 the GES title-source child-property names,
                // same string-blob convention as `effects` above.
                titleParams: "",
                // True if the engine couldn't find this clip's source
                // file on disk the last time it checked (see
                // EditingWorkspace.qml's onClipMediaMissing/
                // updateTimelineEngine) - not persisted, re-derived
                // fresh on every setClips() call.
                mediaMissing: false
            })
            // Remove the dummy element
            clipsModel.remove(0)
        }
    }

    // One DelegateModel per Repeater (see the Stage 3b property block
    // near the top of this file). Both wrap the SAME clipsModel and are
    // kept in lockstep by refilterWindow()/applyWinRun(). The delegate
    // lives HERE, not on the Repeater - that's how DelegateModel works;
    // a Repeater given a DelegateModel takes the delegate from it.
    DelegateModel {
        id: clipDM
        model: clipsModel
        filterOnGroup: "win"
        groups: [ DelegateModelGroup { name: "win"; includeByDefault: false } ]
        delegate: TimelineClip {
            timeline: timelineContainer
            container: contentContainer
            flickable: tracksContentFlickable
            clips: clipsModel
            tracks: tracksModel
        }
    }

    DelegateModel {
        id: transDM
        model: clipsModel
        filterOnGroup: "win"
        groups: [ DelegateModelGroup { name: "win"; includeByDefault: false } ]
        delegate: TimelineTransition {
            timeline: timelineContainer
            clips: clipsModel
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 5
        spacing: 5

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            color: palette.button
            Text { anchors.centerIn: parent; text: "Timeline"; color: "white"; font.bold: true }
        }

        TimelineToolbar {
            id: timelineToolbar
            objectName: "timelineToolbar"
            Layout.fillWidth: true
            timeline: timelineContainer
            tracks: tracksModel
            currentTrackIndex: tracksContentList.currentIndex
            mouseTimeSeconds: timelineContainer.mouseTimeSeconds
            ScrollWheel { id: toolbarWheel; onWheel: function(event) { timelineContainer.wheelOver(toolbarWheel, event) } }
        }

        TimelineRuler {
            id: timelineRulerStrip
            objectName: "timelineRuler"
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            timeline: timelineContainer
            timelineEngine: timelineContainer.timelineEngine
            contentFlickable: tracksContentFlickable
            onScrubbingChanged: if (scrubbing) timelineContainer.playheadTaken()
            // (the corner at the left; the scale has its own)
            ScrollWheel { id: rulerWheel; onWheel: function(event) { timelineContainer.wheelOver(rulerWheel, event) } }
        }

        // the subtitle tracks (no room when there are none)
        SubtitleTracks {
            objectName: "subtitleTracks"
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            visible: subtitleStore.tracks.length > 0
            timeline: timelineContainer
            store: subtitleStore
            flickable: tracksContentFlickable
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: palette.base

            TimelineDropArea {
                x: 0
                y: 0
                width: parent.width
                height: parent.height
                timeline: timelineContainer
                clips: clipsModel
                workspace: timelineContainer.workspace
                flickable: tracksContentFlickable
                headerWidth: 150
                z: 100
            }

            Row {
                anchors.fill: parent
                spacing: 0

                ListView {
                    id: tracksHeadersList
                    objectName: "trackHeaders"
                    width: 150
                    height: parent.height
                    model: tracksModel
                    clip: true
                    spacing: 1
                    interactive: false
                    // the wheel over the headers scrolls the tracks up / down; sideways when all of them are seen
                    ScrollWheel {
                        id: headersWheel
                        onWheel: function(event) {
                            var f = tracksContentFlickable
                            if (f.contentHeight <= f.height || (event.modifiers & Qt.ControlModifier)) { timelineContainer.wheelOver(headersWheel, event); return }
                            var delta = headersWheel.amount(event)
                            f.contentY = Math.max(0, Math.min(f.contentY - delta, Math.max(0, f.contentHeight - f.height)))
                        }
                    }
                    delegate: TimelineTrackHeader {
                        tracks: tracksModel
                        contentList: tracksContentList
                        timeline: timelineContainer
                    }
                }

                Rectangle {
                    id: trackContentArea
                    width: parent.width - 150
                    height: parent.height
                    color: palette.base
                    clip: true

                    // Empty timeline space: drag (mouse or finger) scrolls,
                    // a plain click deselects everything. Clips,
                    // transitions and scrollbars lie above and accept their
                    // own presses first.
                    TimelinePanArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton
                        z: 0
                        flickable: tracksContentFlickable
                        onPanStarted: timelineContainer.holdPlayheadFollow()

                        onPositionChanged: function(mouse) {
                            var timeX = mouse.x + tracksContentFlickable.contentX
                            timelineContainer.mouseTimeSeconds = Math.max(0, timeX / pixelsPerSecond)
                        }

                        onExited: {
                            timelineContainer.mouseTimeSeconds = 0
                        }

                        // (Ctrl / Shift: a miss while picking several clips keeps them)
                        onClicked: function(mouse) {
                            if (moved || (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier))) return
                            timelineContainer.selectOnly("")
                            timelineContainer.clearTransitionSelection()
                            subtitleStore.select("", [])
                        }
                    }

                    // Middle button: scrolls from anywhere, over clips too.
                    TimelinePanArea {
                        anchors.fill: parent
                        acceptedButtons: Qt.MiddleButton
                        z: 90
                        flickable: tracksContentFlickable
                        onPanStarted: timelineContainer.holdPlayheadFollow()
                    }

                    ScrollWheel {
                        id: tracksWheel
                        onWheel: function(event) {
                            if (event.modifiers & Qt.ShiftModifier) {
                                // track height, 8 px per wheel notch
                                var n = tracksWheel.notches(event)
                                if (n !== 0) timelineContainer.setTrackHeight(timelineContainer.trackHeight + 8 * n)
                            } else {
                                timelineContainer.wheelOver(tracksWheel, event)
                            }
                        }
                    }

                    Flickable {
                        id: tracksContentFlickable
                        objectName: "tracksFlickable"
                        property bool panning: false   // set by TimelinePanArea
                        anchors.fill: parent
                        contentWidth: pixelsPerSecond * totalSeconds
                        contentHeight: tracksContentList.contentHeight
                        boundsBehavior: Flickable.StopAtBounds
                        clip: true
                        interactive: false

                        // Stage 3b window triggers. Pure READERS - these
                        // never write contentX, so they do not disturb the
                        // bidirectional contentX sync with TimelineRuler's
                        // rulerFlickable (both sides of that sync are
                        // already inequality-guarded).
                        onContentXChanged: timelineContainer.scheduleRefilter()
                        onWidthChanged: timelineContainer.scheduleRefilter()
                        // Track headers scroll with their tracks
                        onContentYChanged: if (tracksHeadersList.contentY !== contentY) tracksHeadersList.contentY = contentY

                        Rectangle {
                            x: timelineEngine ? (timelineEngine.position / 1000) * pixelsPerSecond - 1 : -1
                            width: 2
                            height: parent.height
                            color: "#ff4444"
                            z: 50
                        }

                        ListView {
                            id: tracksContentList
                            width: pixelsPerSecond * totalSeconds
                            // The invisible default highlight item follows the row's width at
                            // 400 px/s: after a zoom the window was redrawn at full rate for
                            // up to minutes. Jump instead.
                            highlightResizeDuration: 0
                            highlightMoveDuration: 0
                            height: parent.height
                            model: tracksModel
                            clip: false
                            spacing: 1
                            interactive: false
                            z: 1
                            delegate: Rectangle {
                                width: tracksContentList.width
                                height: timelineContainer.trackHeight - 1
                                color: tracksContentList.currentIndex === index ? "#2d2d33" : "#28282e"   // Resolve's empty track
                                border.color: "#1e1e22"
                                border.width: 1
                            }
                        }

                        Rectangle {
                            id: contentContainer
                            width: pixelsPerSecond * totalSeconds
                            height: tracksModel.count * trackHeight
                            z: 10
                            color: "transparent"

                            Repeater { model: clipDM }
                            Repeater { model: transDM }

                            // Locked tracks: hatched, over the clips too (takes no input).
                            Repeater {
                                model: tracksModel
                                delegate: Canvas {
                                    objectName: "lockHatch_" + model.trackId
                                    visible: model.locked === true
                                    z: 40
                                    // only the part in view: the lane may be far wider than a canvas can be
                                    x: tracksContentFlickable.contentX
                                    y: index * timelineContainer.trackHeight
                                    width: tracksContentFlickable.width
                                    height: timelineContainer.trackHeight - 1
                                    onWidthChanged: requestPaint()
                                    onHeightChanged: requestPaint()
                                    onXChanged: requestPaint()
                                    onVisibleChanged: requestPaint()
                                    onPaint: {
                                        var g = getContext("2d")
                                        g.clearRect(0, 0, width, height)
                                        g.fillStyle = "rgba(0, 0, 0, 0.35)"
                                        g.fillRect(0, 0, width, height)
                                        g.strokeStyle = "rgba(255, 255, 255, 0.16)"
                                        g.lineWidth = 2
                                        g.beginPath()
                                        // stripes fixed to the timeline, not to the view
                                        for (var sx = -(x % 14) - height; sx < width; sx += 14) {
                                            g.moveTo(sx, height)
                                            g.lineTo(sx + height, 0)
                                        }
                                        g.stroke()
                                    }
                                }
                            }
                        }
                    }

                    ScrollBar {
                        id: horizontalScrollBar
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.rightMargin: verticalScrollBar.width
                        height: 12
                        orientation: Qt.Horizontal
                        policy: ScrollBar.AlwaysOn
                        size: tracksContentFlickable.width / tracksContentFlickable.contentWidth
                        position: tracksContentFlickable.contentX / tracksContentFlickable.contentWidth
                        onPositionChanged: { if (pressed) tracksContentFlickable.contentX = position * tracksContentFlickable.contentWidth }
                    }

                    ScrollBar {
                        id: verticalScrollBar
                        anchors.top: parent.top
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: horizontalScrollBar.height
                        width: 12
                        orientation: Qt.Vertical
                        policy: ScrollBar.AlwaysOn
                        size: tracksContentFlickable.height / tracksContentFlickable.contentHeight
                        position: tracksContentFlickable.contentY / tracksContentFlickable.contentHeight
                        onPositionChanged: { if (pressed) tracksContentFlickable.contentY = position * tracksContentFlickable.contentHeight }
                    }
                }
            }
        }
    }

    // A real top-level Window, not a Quick-scene Dialog/Popup. A Popup
    // centered anywhere in the main window can end up behind the
    // Project/Source Monitor's native video child window (GStreamer's
    // video-overlay embedding always composites above the whole Quick
    // scene in the window manager's stacking order) - and since panel
    // layout can change with window size, there's no single "safe" spot
    // to park a Popup that's guaranteed to never overlap the video area.
    // A genuine top-level window sidesteps the problem entirely: the
    // window manager stacks it above ALL of the app's windows (including
    // native video children) the normal way, the same as any other
    // dialog on the desktop.
    // showTimelineNotice() target: transient, non-modal, bottom center.
    Rectangle {
        id: timelineNoticeBox
        property alias text: timelineNotice.text
        z: 1000
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 24
        width: Math.min(parent.width - 32, timelineNotice.implicitWidth + 24)
        height: timelineNotice.implicitHeight + 12
        radius: 4
        color: "#d0302a24"
        border.color: "#e0a040"
        visible: timelineNotice.opacity > 0
        Label {
            id: timelineNotice
            anchors.centerIn: parent
            width: Math.min(implicitWidth, timelineNoticeBox.parent ? timelineNoticeBox.parent.width - 56 : implicitWidth)
            wrapMode: Text.WordWrap
            color: "white"
            opacity: 0
            Behavior on opacity { NumberAnimation { duration: 300 } }
        }
        Timer {
            id: timelineNoticeTimer
            interval: 5000
            onTriggered: timelineNotice.opacity = 0
        }
    }

    Window {
        id: splitBlockedWindow
        title: "Cannot split here"
        modality: Qt.ApplicationModal
        flags: Qt.Dialog
        width: 380
        height: 170
        visible: false
        color: palette.window

        property var mainWin: timelineContainer.Window.window
        transientParent: mainWin
        x: mainWin ? mainWin.x + (mainWin.width - width) / 2 : 100
        y: mainWin ? mainWin.y + (mainWin.height - height) / 2 : 100

        // Named "present" rather than "show" to avoid shadowing Window's
        // own built-in show()/raise()/requestActivate() invokable methods.
        function present() {
            visible = true
            raise()
            requestActivate()
        }

        // Esc = the only button (it just closes the message)
        Shortcut {
            sequences: [StandardKey.Cancel]
            enabled: splitBlockedWindow.visible
            onActivated: splitBlockedWindow.visible = false
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 16
            spacing: 12

            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: palette.windowText
                text: "The playhead is inside a transition's crossfade. Splitting there would leave the transition in a broken state.\n\nMove the playhead outside the transition, or remove the transition first."
            }

            Button {
                text: "OK"
                Layout.alignment: Qt.AlignRight
                onClicked: splitBlockedWindow.visible = false
            }
        }
    }

    // Which area was clicked last (the clipboard keys act on it); the press
    // goes on to whatever is underneath.
    MouseArea {
        anchors.fill: parent
        z: 100000
        acceptedButtons: Qt.AllButtons
        onPressed: function(mouse) {
            clipClipboard.area = "timeline"
            mouse.accepted = false
        }
    }
}
