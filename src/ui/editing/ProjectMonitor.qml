import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import QtQuick.Window
import VideoEditor 1.0
// qml6glsink spike (feature/qml6-gl-video-sink branch only) - renders
// straight into the QML scene graph instead of a native child X11 window.
// Only takes effect when timelineEngine.glVideoSink is true (gated on
// GCS_VIDEO_SINK=qml6glsink in TimelineEngine.cpp) - see Qml6GLSink.h.
import org.freedesktop.gstreamer.Qt6GLVideoItem 1.0
import "../components"

// Project Monitor (Timeline Preview)
Rectangle {
    id: projectMonitor

    width: parent ? parent.width / 2 - 1 : 400
    height: parent ? parent.height : 600
    color: palette.window

    // Properties
    property var timelineEngine: null
    property var formatTimecode: null
    property var updateTimelineEngine: null
    // The EditingWorkspace root item - used to hand keyboard focus back
    // to it (and thus to the timeline's own shortcuts) after a control
    // inside this panel grabs it (see previewScaleCombo.onActivated).
    property var workspace: null
    // Size of the monitor's picture AREA (the monitor's "chrome" is panel size
    // minus this). Not the video item: zoomed in, that is larger than the area.
    readonly property real videoAreaWidth: monitorSurround.width - 2 * frameMargin
    readonly property real videoAreaHeight: monitorSurround.height - 2 * frameMargin
    // Room for the dashed canvas outline outside the picture.
    readonly property int frameMargin: showCanvasFrame ? 2 : 0

    // ---- Zoom (the picture inside the monitor area) ----------------------
    // "fit": the whole canvas fits the area (letterboxed). A percentage:
    // 100 = one TIMELINE pixel per physical screen pixel (also with a proxy
    // or a Half / Quarter preview: those are then shown upscaled). Larger
    // than the area: cropped, middle-drag pans, Ctrl+wheel steps the zoom.
    readonly property var zoomEntries: [
        { key: "fit", label: "Fit", z: 0 },
        { key: "6.25", label: "6.25%", z: 0.0625 },
        { key: "12.5", label: "12.5%", z: 0.125 },
        { key: "25", label: "25%", z: 0.25 },
        { key: "50", label: "50%", z: 0.5 },
        { key: "75", label: "75%", z: 0.75 },
        { key: "100", label: "100% (actual pixels)", z: 1 },
        { key: "200", label: "200%", z: 2 },
        { key: "300", label: "300%", z: 3 }
    ]
    property string zoomKey: "fit"
    readonly property real zoomFactor: {
        for (var i = 0; i < zoomEntries.length; i++) if (zoomEntries[i].key === zoomKey) return zoomEntries[i].z
        return 0
    }
    // Pan offset of a zoomed picture from the centre (logical px), clamped below.
    property real panX: 0
    property real panY: 0
    // The zoomed picture's size in logical px (0 when fitting).
    readonly property real zoomPicW: {
        var te = projectMonitor.timelineEngine
        if (zoomFactor <= 0 || !te || te.canvasWidth <= 0) return 0
        return te.canvasWidth * zoomFactor / (Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1)
    }
    readonly property real zoomPicH: {
        var te = projectMonitor.timelineEngine
        if (zoomFactor <= 0 || !te || te.canvasHeight <= 0) return 0
        return te.canvasHeight * zoomFactor / (Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1)
    }
    function clampPan(v, pic, area) { var m = Math.max(0, (pic - area) / 2); return Math.max(-m, Math.min(m, v)) }
    function setZoom(key) {
        zoomKey = key
        panX = 0; panY = 0
    }
    // The zoom the picture is shown at now (also when fitting), as a factor.
    function effectiveZoom() {
        var te = projectMonitor.timelineEngine
        if (zoomFactor > 0) return zoomFactor
        if (!te || te.canvasWidth <= 0 || te.canvasHeight <= 0) return 1
        var dpr = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
        return Math.min(videoAreaWidth / te.canvasWidth, videoAreaHeight / te.canvasHeight) * dpr
    }
    // Ctrl+wheel: the next / previous percentage from the current zoom.
    function stepZoom(up) {
        var cur = effectiveZoom()
        var best = null
        for (var i = 1; i < zoomEntries.length; i++) {
            var z = zoomEntries[i].z
            if (up && z > cur * 1.001) { best = zoomEntries[i]; break }
            if (!up && z < cur * 0.999) best = zoomEntries[i]
        }
        if (best) {
            var oldKey = zoomKey, oldZ = cur
            zoomKey = best.key
            // keep the same picture point in the middle
            panX = clampPan(panX * best.z / oldZ, zoomPicW, videoAreaWidth)
            panY = clampPan(panY * best.z / oldZ, zoomPicH, videoAreaHeight)
            if (oldKey === "fit") { panX = 0; panY = 0 }
        }
    }
    // The picture inside the video area (letterboxed canvas) and a layer above
    // it, both in the video area's coordinates: the Colour tab draws its
    // window outlines there.
    readonly property rect pictureRect: Qt.rect(canvasFrameOutline.picX, canvasFrameOutline.picY,
                                                canvasFrameOutline.picW, canvasFrameOutline.picH)
    property alias overlayLayer: overlayLayer
    property alias headerRightSlot: headerRightSlot
    // "Monitor size" combo: the monitor AREA's size in physical px - fixed
    // widths, the height following the canvas aspect (even-rounded), plus
    // "Fit", which the workspace resolves (largest area the window allows,
    // all minimums respected). The picture inside follows the zoom combo.
    readonly property var sizeEntries: {
        var te = projectMonitor.timelineEngine
        var cw = te ? te.canvasWidth : 0
        var ch = te ? te.canvasHeight : 0
        var out = []
        if (cw > 0 && ch > 0) {
            var widths = [640, 960, 1280, 1600, 1920]
            for (var i = 0; i < widths.length; i++) {
                var w = widths[i], h = Math.floor(w * ch / cw) & ~1
                out.push({ key: String(w), label: w + "\u00d7" + h, w: w, h: h })
            }
        }
        out.push({ key: "max", label: "Fit", w: 0, h: 0 })
        return out
    }
    // Key of the entry the user picked last ("" = nothing chosen yet).
    property string chosenKey: ""
    // Resize the editing layout so the picture has the entry's size (in
    // logical px: physical / devicePixelRatio). See
    // EditingWorkspace.fitProjectMonitorTo(). Delivered frames are always
    // canvas (or canvas / preview-scale) sized, so this only moves panes.
    function applySizeEntry(entry) {
        var te = projectMonitor.timelineEngine
        if (!workspace || !te || te.canvasWidth <= 0 || te.canvasHeight <= 0) return
        var dpr = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
        var w = entry.w, h = entry.h
        if (entry.key === "max") {
            // Far larger than any window: fitProjectMonitorTo() scales the
            // target down (canvas aspect kept) to the largest that fits.
            w = 100000
            h = 100000 * te.canvasHeight / te.canvasWidth
        }
        else {
            // Labels are even-rounded; give the video item the exact canvas
            // aspect height (rounded up) so the picture gets exactly the
            // labelled width.
            h = Math.ceil(w * te.canvasHeight / te.canvasWidth)
        }
        workspace.fitProjectMonitorTo(w / dpr, h / dpr)
    }
    // Outline around the project canvas (GL sink path only). QSettings may
    // hand back the strings "true"/"false", so convert explicitly.
    property bool showCanvasFrame: {
        var v = Backend.getSetting("monitor/showCanvasFrame", false)
        return v === true || String(v) === "true"
    }

    // Function to toggle play/pause (can be called from parent)
    function togglePlayPause() {
        playPauseButton.clicked()
    }

    // Called by EditingWorkspace.loadProjectJSON() after every project
    // load - see the call site's own comment for why activeProxyRow's
    // live signal-driven refresh alone isn't enough.
    function refreshActiveProxyModel() {
        activeProxyRow.refreshModel()
    }

    // Re-reads the monitor/showCanvasFrame setting (app-wide view
    // preference). Called after Project Settings' OK, since the checkbox
    // now lives there (plan_home_end_canvasframe.md).
    function refreshCanvasFrameSetting() {
        var v = Backend.getSetting("monitor/showCanvasFrame", false)
        showCanvasFrame = (v === true || String(v) === "true")
    }

    // The real handler of the "Active proxy" combo (also called directly by
    // the UI tests, which cannot operate the popup under Xephyr). Switching
    // which ALREADY-generated set preview uses never prompts and never
    // cancels anything queued (proxy_build_plan.md J.3.5). Shows the
    // window-wide blocking overlay (main.qml beginProxySwitch) first; the
    // setting write + install/uninstall run after it has been painted.
    // 1 = full, 2 = half, 4 = quarter
    readonly property int previewScale: 1 << previewScaleCombo.currentIndex
    function setPreviewScale(denominator) {
        previewScaleCombo.currentIndex = denominator === 4 ? 2 : denominator === 2 ? 1 : 0
        timelineEngine.setPreviewScale(denominator)
    }

    function switchActiveProxy(variant) {
        // variant: "<WxH>@<format>", "" = the original media
        if (variant === Backend.proxyActiveVariant()) {
            console.log("ProxySwitch: '" + variant + "' is already active - nothing to do")
            return
        }
        var win = Window.window
        var label = variant === ""
            ? "Switching to original media\u2026" : "Switching proxy to " + variantLabel(variant) + "\u2026"
        // The setting is written at once (a save before the overlay's apply step must see
        // it); the apply step writes it again and installs.
        Backend.setProxyActiveVariant(variant)
        win.beginProxySwitch(label, function() {
            Backend.setProxyActiveVariant(variant)
            return Backend.refreshProxyInstallations()
        })
    }

    // "960x540 \u00b7 H.264 all-intra" for "960x540@h264_intra"
    readonly property var proxyFormatLabels: ({
        "h264_intra": "H.264 all-intra", "h264_longgop": "H.264 long-GOP", "h265_intra": "H.265 all-intra",
        "raw_i420": "Raw I420", "dnxhr_lb": "DNxHR LB"
    })
    function variantLabel(variant) {
        if (variant === "") return "Original (no proxy)"
        var at = variant.indexOf("@")
        var fmt = variant.substring(at + 1)
        return variant.substring(0, at) + " \u00b7 " + (proxyFormatLabels[fmt] || fmt)
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 5
        spacing: 5

        // Header
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 25
            color: palette.button

            Text {
                anchors.centerIn: parent
                text: "Project Monitor"
                color: "white"
                font.pixelSize: 12
                // Not enough room between the zoom and size combos when narrow.
                visible: parent.width >= 520
            }

            // Right end of the header for a workspace's own controls (Colour: Off / Highlight / Matte B/W)
            Item {
                id: headerRightSlot
                objectName: "monitorHeaderRight"
                anchors.right: parent.right
                anchors.rightMargin: 3
                anchors.verticalCenter: parent.verticalCenter
                width: childrenRect.width
                height: 22
            }

            // Zoom of the picture inside the monitor area (all layouts).
            ComboBox {
                id: zoomCombo
                objectName: "monitorZoomCombo"
                anchors.left: parent.left
                anchors.leftMargin: 3
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(150, parent.width / 2 - 6)
                height: 22
                font.pixelSize: 11
                model: projectMonitor.zoomEntries
                textRole: "label"
                displayText: "Zoom: " + currentText
                currentIndex: {
                    for (var i = 0; i < projectMonitor.zoomEntries.length; i++)
                        if (projectMonitor.zoomEntries[i].key === projectMonitor.zoomKey) return i
                    return 0
                }
                Accessible.role: Accessible.ComboBox
                Accessible.name: "Monitor zoom"
                // the native-window output (no GL item) always fits
                enabled: projectMonitor.timelineEngine && projectMonitor.timelineEngine.glVideoSink
                ToolTip.visible: hovered && !popup.visible
                ToolTip.delay: 500
                ToolTip.text: "Zoom: Fit shows the whole canvas; 100% shows one timeline pixel per screen\n"
                              + "pixel (actual pixels). Zoomed in, drag with the middle mouse button to move\n"
                              + "around; Ctrl+wheel over the picture zooms."
                onActivated: function(index) {
                    var e = projectMonitor.zoomEntries[index]
                    if (e) projectMonitor.setZoom(e.key)
                    if (projectMonitor.workspace) projectMonitor.workspace.forceActiveFocus()
                }
            }

            // Editing layout only: size the monitor so the picture has a
            // chosen size. Lives in the header (not the control row) so it
            // stays reachable when the monitor is dragged narrow and the
            // control rows overlap.
            ComboBox {
                id: sizeCombo
                anchors.right: parent.right
                anchors.rightMargin: 3
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(165, parent.width - 6)
                height: 22
                font.pixelSize: 11
                visible: projectMonitor.workspace && projectMonitor.workspace.layoutMode === "editing"
                model: projectMonitor.sizeEntries
                textRole: "label"
                displayText: {
                    var e = projectMonitor.sizeEntries
                    for (var i = 0; i < e.length; i++)
                        if (e[i].key === projectMonitor.chosenKey) return e[i].label
                    return "Size"
                }
                Accessible.role: Accessible.ComboBox
                Accessible.name: "Monitor size"
                ToolTip.visible: hovered && !popup.visible
                ToolTip.delay: 500
                ToolTip.text: "Monitor size: resizes the panels so the Project Monitor's picture area\n"
                              + "is this big (physical pixels, the timeline's aspect). Fit: as large as\n"
                              + "the window allows. How big the picture is inside: the zoom on the left."

                onActivated: function(index) {
                    var e = projectMonitor.sizeEntries[index]
                    if (!e) return
                    projectMonitor.chosenKey = e.key
                    projectMonitor.applySizeEntry(e)
                    // Same reason as previewScaleCombo: hand focus back so
                    // Space etc. keep working.
                    if (projectMonitor.workspace) projectMonitor.workspace.forceActiveFocus()
                }
            }
        }

        // Video display area. #1a1a1a around the picture, the canvas black (as in Resolve's viewer): the GL
        // item draws only the letterboxed picture, so the canvas edge shows even
        // on a black picture. The dashed outline below is an optional extra.
        Rectangle {
            id: monitorSurround
            objectName: "monitorSurround"
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: projectMonitor.timelineEngine && projectMonitor.timelineEngine.glVideoSink ? "#1a1a1a" : "black"
            clip: true

            // Zoomed picture: middle-drag pans, Ctrl+wheel zooms. Other buttons
            // and plain wheel go through (overlays, the Colour tab's tools).
            MouseArea {
                id: zoomPanArea
                objectName: "zoomPanArea"
                anchors.fill: parent
                // BELOW the overlay layer (z 20): the overlays' own cursors (the Colour
                // tab's picker cross) win; middle button / Ctrl+wheel still reach here
                z: 15
                acceptedButtons: Qt.MiddleButton
                property real lastX: 0
                property real lastY: 0
                cursorShape: pressed ? Qt.ClosedHandCursor : Qt.ArrowCursor
                onPressed: function(m) { lastX = m.x; lastY = m.y }
                onPositionChanged: function(m) {
                    if (projectMonitor.zoomFactor <= 0) return
                    projectMonitor.panX = projectMonitor.clampPan(projectMonitor.panX + m.x - lastX,
                                                                  projectMonitor.zoomPicW, projectMonitor.videoAreaWidth)
                    projectMonitor.panY = projectMonitor.clampPan(projectMonitor.panY + m.y - lastY,
                                                                  projectMonitor.zoomPicH, projectMonitor.videoAreaHeight)
                    lastX = m.x; lastY = m.y
                }
                onWheel: function(w) {
                    if (!(w.modifiers & Qt.ControlModifier)) { w.accepted = false; return }
                    projectMonitor.stepZoom(w.angleDelta.y > 0)
                }
            }

            Component.onCompleted: {
                console.log("Timeline Preview Rectangle created, size:", width, "x", height)
            }

            // qml6glsink spike: GstGLQt6VideoItem renders directly into
            // the QML scene graph - no native child window, no
            // GstVideoOverlay window-handle plumbing. Only active when
            // timelineEngine.glVideoSink is true.
            GstGLQt6VideoItem {
                id: timelineGLVideoItem
                // Fit: the whole area (minus room for the canvas outline); the
                // item centres the canvas inside. Zoomed: exactly the picture's
                // size, centred + panned (the surround clips what sticks out).
                readonly property bool zoomed: projectMonitor.zoomPicW > 0
                readonly property real m: projectMonitor.frameMargin
                x: zoomed ? m + (projectMonitor.videoAreaWidth - projectMonitor.zoomPicW) / 2
                            + projectMonitor.clampPan(projectMonitor.panX, projectMonitor.zoomPicW, projectMonitor.videoAreaWidth)
                          : m
                y: zoomed ? m + (projectMonitor.videoAreaHeight - projectMonitor.zoomPicH) / 2
                            + projectMonitor.clampPan(projectMonitor.panY, projectMonitor.zoomPicH, projectMonitor.videoAreaHeight)
                          : m
                width: zoomed ? projectMonitor.zoomPicW : projectMonitor.videoAreaWidth
                height: zoomed ? projectMonitor.zoomPicH : projectMonitor.videoAreaHeight
                visible: projectMonitor.timelineEngine && projectMonitor.timelineEngine.glVideoSink

                // itemInitialized only goes true once this item has a
                // QQuickWindow AND that window's scene graph has
                // initialized a live GL context (onSceneGraphInitialized)
                // - strictly later than Component.onCompleted.
                // ges_pipeline_preview_set_video_sink() drives the sink to
                // GST_STATE_READY synchronously and fails outright if the
                // item isn't GL-ready yet, so this is the only safe place
                // to call setGLVideoItem().
                onItemInitializedChanged: {
                    if (itemInitialized && projectMonitor.timelineEngine) {
                        console.log("Timeline GstGLQt6VideoItem initialized, wiring to TimelineEngine")
                        projectMonitor.timelineEngine.setGLVideoItem(timelineGLVideoItem)
                    }
                }
                Component.onCompleted: {
                    if (itemInitialized && projectMonitor.timelineEngine) {
                        projectMonitor.timelineEngine.setGLVideoItem(timelineGLVideoItem)
                    }
                }
                Component.onDestruction: {
                    if (projectMonitor.timelineEngine) {
                        projectMonitor.timelineEngine.clearGLVideoItem()
                    }
                }
            }

            // The last picture, held over a full timeline rebuild
            // (TimelineEngine.frameHeld): same geometry and fit as the video
            // item, so the rebuild's cleared sink / re-preroll frame is never
            // seen; released once the rebuilt timeline shows the playhead.
            Image {
                id: heldFrameImage
                objectName: "heldFrameImage"
                readonly property bool held: !!projectMonitor.timelineEngine && projectMonitor.timelineEngine.frameHeld
                x: timelineGLVideoItem.x
                y: timelineGLVideoItem.y
                width: timelineGLVideoItem.width
                height: timelineGLVideoItem.height
                visible: held && timelineGLVideoItem.visible
                fillMode: Image.PreserveAspectFit
                asynchronous: false
                cache: false
                smooth: true
                source: held ? "image://heldframe/" + projectMonitor.timelineEngine.heldFrameKey : ""
            }

            VideoUnavailableOverlay {
                glItem: timelineGLVideoItem
                monitored: projectMonitor.timelineEngine && projectMonitor.timelineEngine.glVideoSink
            }

            Item {
                id: overlayLayer
                objectName: "monitorOverlayLayer"
                anchors.fill: parent
                z: 20
            }

            // What is said at the playhead (Transcript tab: Show on Monitors)
            TimelineTranscript {
                id: said
                active: root.transcripts.onMonitors
                store: root.transcripts
                panel: projectMonitor.workspace ? projectMonitor.workspace.timelinePanel : null
                seconds: active && projectMonitor.timelineEngine ? projectMonitor.timelineEngine.position / 1000 : 0
            }
            TranscriptOverlay {
                objectName: "projectMonitorTranscript"
                x: projectMonitor.pictureRect.x; y: projectMonitor.pictureRect.y
                width: projectMonitor.pictureRect.width; height: projectMonitor.pictureRect.height
                z: 12
                look: root.transcripts.look
                text: said.active ? said.text : ""
                visible: text !== "" && width > 0 && !subtitleItem.on
            }
            // the subtitle track that is shown: as in the rendered video
            SubtitleItem {
                id: subtitleItem
                objectName: "projectMonitorSubtitles"
                readonly property var subs: projectMonitor.workspace && projectMonitor.workspace.timelinePanel ? projectMonitor.workspace.timelinePanel.subtitles : null
                readonly property bool on: !!subs && subs.shown !== null
                x: projectMonitor.pictureRect.x; y: projectMonitor.pictureRect.y
                width: projectMonitor.pictureRect.width; height: projectMonitor.pictureRect.height
                z: 12
                visible: on && text !== "" && width > 0
                look: on ? subs.shownLook : ({})
                text: on && projectMonitor.timelineEngine ? subs.textAt(projectMonitor.timelineEngine.position / 1000 + 0.001) : ""
            }

            // Canvas outline: 1 px just outside the letterboxed picture, dashed in the
            // timeline's two clip colours (video blue / audio green) so it shows on any
            // picture: a solid blue path under a green dashed one.
            Item {
                id: canvasFrameOutline
                objectName: "canvasFrameOutline"
                readonly property color colorA: "#43769f"   // TimelineClip video blue
                readonly property color colorB: "#448f64"   // TimelineClip audio green
                readonly property int dash: 6
                readonly property real cw: projectMonitor.timelineEngine ? projectMonitor.timelineEngine.canvasWidth : 0
                readonly property real ch: projectMonitor.timelineEngine ? projectMonitor.timelineEngine.canvasHeight : 0
                readonly property bool ok: cw > 0 && ch > 0 && timelineGLVideoItem.width > 0 && timelineGLVideoItem.height > 0
                // The GL item centres the frame with integer arithmetic
                // (gst_video_sink_center_rect: truncated size, truncated
                // offset), so mirror that to land on the same pixels.
                readonly property int itemW: Math.floor(timelineGLVideoItem.width)
                readonly property int itemH: Math.floor(timelineGLVideoItem.height)
                readonly property bool fitW: ok && itemW * ch <= itemH * cw
                readonly property int picW: !ok ? 0 : (fitW ? itemW : Math.floor(itemH * cw / ch))
                readonly property int picH: !ok ? 0 : (fitW ? Math.floor(itemW * ch / cw) : itemH)
                readonly property int picX: Math.round(timelineGLVideoItem.x) + Math.floor((itemW - picW) / 2)
                readonly property int picY: Math.round(timelineGLVideoItem.y) + Math.floor((itemH - picH) / 2)
                visible: projectMonitor.showCanvasFrame
                         && projectMonitor.timelineEngine && projectMonitor.timelineEngine.glVideoSink
                         && ok
                z: 10
                x: picX - 1
                y: picY - 1
                width: picW + 2
                height: picH + 2

                Shape {
                    anchors.fill: parent
                    // the 1 px line sits on the outermost pixel row/column (x + 0.5)
                    ShapePath {
                        strokeColor: canvasFrameOutline.colorA
                        strokeWidth: 1
                        fillColor: "transparent"
                        startX: 0.5; startY: 0.5
                        PathLine { x: canvasFrameOutline.width - 0.5; y: 0.5 }
                        PathLine { x: canvasFrameOutline.width - 0.5; y: canvasFrameOutline.height - 0.5 }
                        PathLine { x: 0.5; y: canvasFrameOutline.height - 0.5 }
                        PathLine { x: 0.5; y: 0.5 }
                    }
                    ShapePath {
                        strokeColor: canvasFrameOutline.colorB
                        strokeWidth: 1
                        fillColor: "transparent"
                        strokeStyle: ShapePath.DashLine
                        dashPattern: [canvasFrameOutline.dash, canvasFrameOutline.dash]   // in stroke widths
                        capStyle: ShapePath.FlatCap
                        startX: 0.5; startY: 0.5
                        PathLine { x: canvasFrameOutline.width - 0.5; y: 0.5 }
                        PathLine { x: canvasFrameOutline.width - 0.5; y: canvasFrameOutline.height - 0.5 }
                        PathLine { x: 0.5; y: canvasFrameOutline.height - 0.5 }
                        PathLine { x: 0.5; y: 0.5 }
                    }
                }
            }

            // Video rendering area for timeline (native-window path - only
            // actually shown/mapped when NOT using the GL item above;
            // VideoOutput.cpp's own updateVisibility() keeps its native
            // window unmapped whenever this is invisible, so there's never
            // two live video sinks fighting over the same panel).
            // The native-window path only exists on Qt's xcb platform (it embeds
            // an X11 child window); on native Wayland the item is never created.
            Loader {
                id: timelineVideoLoader
                anchors.fill: parent
                active: !(projectMonitor.timelineEngine && projectMonitor.timelineEngine.glVideoSink)
                        && Backend.platformName === "xcb"
                sourceComponent: Component {
                VideoOutput {
                    anchors.fill: parent
                    visible: projectMonitor.timelineEngine ? !projectMonitor.timelineEngine.inGap : true

                    Component.onCompleted: {
                        console.log("Timeline VideoOutput created, visible:", visible, "size:", width, "x", height)
                    }

                    onWidthChanged: {
                        console.log("Timeline VideoOutput width changed:", width)
                        if (width > 0 && height > 0 && windowId > 0 && projectMonitor.timelineEngine) {
                            // Re-set window ID when geometry becomes valid
                            console.log("Re-setting window ID after geometry change")
                            projectMonitor.timelineEngine.setWindowId(windowId)
                            projectMonitor.timelineEngine.refreshVideo()
                        }
                    }

                    onHeightChanged: {
                        console.log("Timeline VideoOutput height changed:", height)
                        if (width > 0 && height > 0 && windowId > 0 && projectMonitor.timelineEngine) {
                            // Re-set window ID when geometry becomes valid
                            console.log("Re-setting window ID after geometry change")
                            projectMonitor.timelineEngine.setWindowId(windowId)
                            projectMonitor.timelineEngine.refreshVideo()
                        }
                    }

                    onWindowIdChanged: {
                        console.log("Timeline VideoOutput window ID ready:", windowId, "size:", width, "x", height)
                        console.log("Timeline VideoOutput visible:", visible, "parent visible:", parent.visible)

                        if (windowId === 0) {
                            // The native video window was actually destroyed
                            // (VideoOutput.releaseResources()) - without this,
                            // the engine keeps a handle to a dead X window.
                            console.log("Timeline VideoOutput window ID cleared - native window destroyed")
                            if (projectMonitor.timelineEngine) {
                                projectMonitor.timelineEngine.clearWindowId()
                            }
                            return
                        }

                        if (width > 0 && height > 0 && projectMonitor.timelineEngine) {
                            projectMonitor.timelineEngine.setWindowId(windowId)
                            // Try refresh after delays
                            Qt.callLater(function() {
                                console.log("Calling refreshVideo after window ID set")
                                if (projectMonitor.timelineEngine) {
                                    projectMonitor.timelineEngine.refreshVideo()
                                }
                            })
                        } else {
                            console.log("WARNING: VideoOutput has invalid size, waiting for geometry...")
                        }
                    }

                    onVisibleChanged: {
                        console.log("Timeline VideoOutput visibility changed:", visible)
                        if (visible && width > 0 && height > 0 && windowId > 0 && projectMonitor.timelineEngine) {
                            console.log("VideoOutput became visible with valid size, refreshing")
                            projectMonitor.timelineEngine.setWindowId(windowId)
                            projectMonitor.timelineEngine.refreshVideo()
                        }
                    }

                    onSurfaceExposed: {
                        // The native surface just repainted itself black
                        // (X Expose/resize) - re-push the current frame so
                        // a paused/static timeline position doesn't stay wiped.
                        if (projectMonitor.timelineEngine) {
                            projectMonitor.timelineEngine.refreshVideo()
                        }
                    }
                }
                }
            }


            // Only shown when there's genuinely nothing to preview yet -
            // once the timeline has real content, the video itself (native
            // window or GL item) is the thing on screen, not this label.
            Text {
                anchors.centerIn: parent
                visible: !projectMonitor.timelineEngine || projectMonitor.timelineEngine.totalDuration <= 0
                text: "Timeline Preview\n(empty timeline)"
                color: "#888888"
                z: 1
                font.pixelSize: 12
            }
        }

        // Timeline playback controls
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            color: palette.window
            id: bottomBar
            readonly property bool tight: width < 480

            Row {
                id: transportRow
                objectName: "transportRow"
                anchors.left: parent.left
                anchors.leftMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                spacing: 10

                Button {
                    id: playPauseButton
                    icon.source: projectMonitor.timelineEngine && projectMonitor.timelineEngine.playing ? "qrc:/icons/media-pause.svg" : "qrc:/icons/media-play.svg"
                    icon.color: enabled ? "#eff0f1" : "#6d6f73"
                    icon.width: 18
                    icon.height: 18
                    display: AbstractButton.IconOnly
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: projectMonitor.timelineEngine && projectMonitor.timelineEngine.playing ? "Pause" : "Play"
                    width: 35
                    height: 35
                    font.pixelSize: 14
                    // A full GES teardown+rebuild is mid-flight (e.g. an
                    // active-proxy-resolution switch, which the user
                    // reported takes a visible few seconds) - blocking
                    // Play here is the simplest way to keep anyone from
                    // starting playback against a torn-down/partially-
                    // rebuilt timeline.
                    enabled: !(projectMonitor.timelineEngine && projectMonitor.timelineEngine.reloadingAssets)

                    onClicked: {
                        if (!projectMonitor.timelineEngine) {
                            console.error("ERROR: Timeline engine not set!")
                            return
                        }

                        if (projectMonitor.timelineEngine.playing) {
                            // Pause
                            console.log("Timeline pause clicked")
                            projectMonitor.timelineEngine.pause()
                        } else {
                            // Play
                            console.log("Timeline play clicked")

                            if (projectMonitor.timelineEngine.glVideoSink) {
                                // TimelineEngine::play() self-gates on
                                // videoOutputReady() and remembers the
                                // request (m_playRequestedAfterCommit) if
                                // the GL item isn't wired up yet - no QML-
                                // side readiness check needed here.
                                projectMonitor.timelineEngine.play()
                            } else {
                                // Check if VideoOutput is ready
                                const timelineVideoOutput = timelineVideoLoader.item
                                if (!timelineVideoOutput) {
                                    console.error("ERROR: no native video output on the", Backend.platformName, "platform")
                                    return
                                }
                                if (timelineVideoOutput.width <= 0 || timelineVideoOutput.height <= 0) {
                                    console.error("ERROR: VideoOutput not ready! Size:", timelineVideoOutput.width, "x", timelineVideoOutput.height)
                                    console.error("Waiting for VideoOutput to get valid size...")
                                    return
                                }

                                if (timelineVideoOutput.windowId <= 0) {
                                    console.error("ERROR: VideoOutput window ID not ready!")
                                    return
                                }

                                console.log("VideoOutput ready - Size:", timelineVideoOutput.width, "x", timelineVideoOutput.height, "Window ID:", timelineVideoOutput.windowId)

                                // Re-set window ID right before playing to ensure it's current
                                projectMonitor.timelineEngine.setWindowId(timelineVideoOutput.windowId)

                                // NE hívjuk meg az updateTimelineEngine()-t itt!
                                // Ez feleslegesen újraépíti a pipeline-t minden play-nél
                                projectMonitor.timelineEngine.play()
                            }
                        }
                    }
                }

                // Vertical separator
                Rectangle {
                    width: 1
                    height: 30
                    color: "#555555"
                    anchors.verticalCenter: parent.verticalCenter
                }

                // Timecode display
                Text {
                    text: {
                        if (projectMonitor.timelineEngine && projectMonitor.formatTimecode) {
                            return projectMonitor.formatTimecode(projectMonitor.timelineEngine.position)
                        }
                        return "00:00:00:00"
                    }
                    color: "#4a9eff"
                    font.pixelSize: 14
                    font.family: "Monospace"
                    font.bold: true
                    anchors.verticalCenter: parent.verticalCenter
                }

                // How far into the clip under the playhead we are, e.g.
                // "+00:03:12" from that clip's own start - separate from
                // the absolute project timecode to the left.
                Text {
                    text: {
                        if (!projectMonitor.timelineEngine || !projectMonitor.formatTimecode) return ""
                        if (!projectMonitor.workspace || !projectMonitor.workspace.timelinePanel) return ""
                        var playheadSeconds = projectMonitor.timelineEngine.position / 1000.0
                        var clip = projectMonitor.workspace.timelinePanel.clipAtPlayhead(playheadSeconds)
                        if (!clip) return ""
                        var intoClipMs = (playheadSeconds - clip.startTime) * 1000.0
                        return "+" + projectMonitor.formatTimecode(intoClipMs)
                    }
                    visible: text !== "" && !bottomBar.tight
                    color: "#888888"
                    font.pixelSize: 12
                    font.family: "Monospace"
                    anchors.verticalCenter: parent.verticalCenter

                    ToolTip.visible: textMouseArea.containsMouse
                    ToolTip.text: "Time since the start of the clip under the playhead"
                    MouseArea {
                        id: textMouseArea
                        anchors.fill: parent
                        hoverEnabled: true
                    }
                }

                // Vertical separator
                Rectangle {
                    width: 1
                    height: 30
                    color: "#555555"
                    anchors.verticalCenter: parent.verticalCenter
                }

                // Preview render scale - actually reduces the live
                // decode/render resolution (TimelineEngine.setPreviewScale),
                // not just the display widget size, so it's a real
                // performance knob for slower GPUs/high-res footage.
                ComboBox {
                    id: previewScaleCombo
                    anchors.verticalCenter: parent.verticalCenter
                    width: bottomBar.tight ? 85 : 110
                    model: ["Full 1:1", "Half 1:2", "Quarter 1:4"]
                    currentIndex: 0

                    Accessible.role: Accessible.ComboBox
                    Accessible.name: "Preview render scale"
                    ToolTip.visible: hovered && !popup.visible
                    ToolTip.delay: 500
                    ToolTip.text: "Preview render resolution: Half / Quarter decode and render the preview at\n"
                                  + "1/2 or 1/4 of the timeline resolution, for smooth playback on slower\n"
                                  + "machines or heavy footage. Only the preview - the render is always full size."

                    onActivated: function(index) {
                        if (!projectMonitor.timelineEngine) return
                        projectMonitor.setPreviewScale(1 << index)
                        // A ComboBox keeps keyboard focus after selection,
                        // which steals it away from the workspace root -
                        // that's where the timeline's own shortcuts
                        // (Space, Delete, arrow-key seek, etc.) are
                        // handled, so losing focus here silently breaks
                        // them until something else is clicked.
                        if (projectMonitor.workspace) {
                            projectMonitor.workspace.forceActiveFocus()
                        }
                    }
                }
            }

            // proxy_build_plan.md Part J.4.3/J.1.7: "Active proxy" exposed
            // right here too, not just buried in Project Settings - lets
            // you flip between Original/a generated resolution without
            // leaving the monitor. Right-aligned, sized to content (not a
            // Row that fills/stretches) - mirrors the left-hand transport
            // controls' own Row, just anchored to the opposite edge.
            Row {
                id: activeProxyRow
                objectName: "activeProxyRow"
                anchors.right: parent.right
                anchors.rightMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                spacing: 10
                // what the buttons on the left leave: first the label goes, then the list gets narrower
                readonly property real room: parent.width - transportRow.width - 40

                // Refreshed explicitly (not a live model: binding - that
                // only evaluates once, the same staleness trap fixed in
                // ProjectSettingsDialog.qml's own copy of this combo) on
                // every event that could change which variants exist or
                // are installed.
                // Model: the original + every set of the project's list that has at least one
                // ready file; the active one stays listed while its files are still queued.
                property var variantKeys: [""]
                function refreshModel() {
                    var keys = [""]
                    var list = Backend.proxyVariants()
                    var ready = Backend.cacheManager ? Backend.cacheManager.getAvailableProxyVariants() : []
                    var active = Backend.proxyActiveVariant()
                    for (var i = 0; i < list.length; i++)
                        if (ready.indexOf(list[i].key) >= 0 || list[i].key === active) keys.push(list[i].key)
                    // those only a linked project has
                    Backend.linkedProxyVariants().forEach(function(k) { if (keys.indexOf(k) < 0) keys.push(k) })
                    variantKeys = keys
                    activeProxyCombo.model = keys.map(function(k) { return projectMonitor.variantLabel(k) })
                    var idx = keys.indexOf(active)
                    activeProxyCombo.currentIndex = idx >= 0 ? idx : 0
                }

                Connections {
                    target: Backend.cacheManager
                    function onProxyReady() { activeProxyRow.refreshModel() }
                    function onProxyVariantDeleted() { activeProxyRow.refreshModel() }
                }
                Connections {
                    target: Backend
                    function onProxyInstallationChanged() { activeProxyRow.refreshModel() }
                    function onProxyVariantsChanged() { activeProxyRow.refreshModel() }
                }
                Component.onCompleted: refreshModel()

                Rectangle {
                    width: 1
                    height: 30
                    color: "#555555"
                    anchors.verticalCenter: parent.verticalCenter
                }

                Text {
                    id: activeProxyLabel
                    visible: activeProxyRow.room >= implicitWidth + 231
                    text: "Active proxy:"
                    color: "#888888"
                    font.pixelSize: 12
                    anchors.verticalCenter: parent.verticalCenter
                }

                ComboBox {
                    id: activeProxyCombo
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.max(60, Math.min(200, activeProxyRow.room - 11))
                    ToolTip.visible: hovered && !popup.visible && !activeProxyLabel.visible
                    ToolTip.delay: 500
                    ToolTip.text: "Active proxy: " + currentText
                    model: ["Original (no proxy)"]
                    // Blocked while a switch is already rebuilding the
                    // timeline - re-triggering mid-rebuild would just
                    // queue another full teardown+rebuild right behind
                    // the one in flight.
                    enabled: !(projectMonitor.timelineEngine && projectMonitor.timelineEngine.reloadingAssets)

                    Accessible.role: Accessible.ComboBox
                    Accessible.name: "Active proxy resolution"

                    onActivated: function(index) {
                        projectMonitor.switchActiveProxy(activeProxyRow.variantKeys[index])
                        if (projectMonitor.workspace) {
                            projectMonitor.workspace.forceActiveFocus()
                        }
                    }
                }

                Text {
                    text: "⟳ switching…"
                    color: "#f0b030"
                    font.pixelSize: 12
                    anchors.verticalCenter: parent.verticalCenter
                    visible: projectMonitor.timelineEngine && projectMonitor.timelineEngine.reloadingAssets
                }
            }
        }
    }
}
