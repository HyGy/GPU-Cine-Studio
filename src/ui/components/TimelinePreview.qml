import QtQuick
import VideoEditor 1.0
import org.freedesktop.gstreamer.Qt6GLVideoItem 1.0

// Plays one timeline of the store, an own or a linked one, in a clip monitor.
// It has an engine of its own, which lives only while a timeline is shown, and
// the members of VideoEngine the monitors and their seek bar use.
Item {
    id: view

    property var store: null                // TimelineStore
    property var otherEngine: null          // the open timeline's: only one of the two plays
    property string timelineId: ""          // "" = nothing loaded
    // hidden monitors give the decoders and the video memory back
    readonly property bool active: timelineId !== "" && visible

    readonly property var engine: loader.item ? loader.item.engine : null
    readonly property string currentFile: timelineId !== "" ? "timeline:" + timelineId : ""
    readonly property bool playing: !!engine && engine.playing
    readonly property real position: engine && ready ? engine.position : keptPosition
    readonly property real duration: engine && ready ? engine.totalDuration : 0
    readonly property bool loading: active && !ready
    property bool ready: false
    property real keptPosition: 0
    property bool wantPlay: false

    function open(id, autoPlay, seconds) {
        if (id === timelineId) {
            refresh()
            if (seconds >= 0) seekExact(seconds * 1000)
            if (autoPlay) play()
            return
        }
        close()
        keptPosition = Math.max(0, (seconds || 0) * 1000)
        wantPlay = autoPlay === true
        timelineId = id
    }
    function close() {
        timelineId = ""
        wantPlay = false
        keptPosition = 0
    }
    // What is shown may have changed since (the engine skips an unchanged one).
    function refresh() {
        if (!store || timelineId === "") return
        if (!store.items.has(timelineId)) { close(); return }
        if (loader.item) loader.item.load()
    }

    function play() {
        if (!engine || !ready) { wantPlay = timelineId !== ""; return }
        if (otherEngine && otherEngine.playing) otherEngine.pause()
        engine.play()
    }
    function pause() {
        wantPlay = false
        if (engine && engine.playing) engine.pause()
    }
    function stop() { pause(); seekExact(0) }
    function seek(ms) { seekExact(ms) }
    function seekExact(ms) {
        if (engine && ready) engine.seek(Math.round(ms))
        else keptPosition = ms
    }
    function isBusy() { return !!engine && !engine.previewSettled() }
    function currentPosition() { return position }

    onActiveChanged: if (!active) { if (ready && engine) keptPosition = engine.position; wantPlay = false; ready = false }

    Connections {
        target: view.store
        ignoreUnknownSignals: true
        function onRevisionChanged() { if (view.timelineId !== "") Qt.callLater(view.refresh) }
    }
    Connections {
        target: view.otherEngine
        ignoreUnknownSignals: true
        function onPlayingChanged() { if (view.otherEngine.playing) view.pause() }
    }

    Loader {
        id: loader
        anchors.fill: parent
        active: view.active
        sourceComponent: Item {
            id: stage
            readonly property var engine: tlEngine

            // The whole timeline is one clip of itself: the picture and sound
            // it has as a clip on a timeline.
            function load() {
                var c = view.store.previewClips(view.timelineId)
                if (c.canvas) tlEngine.setCanvas(c.canvas.width, c.canvas.height, c.canvas.fps)
                // a small picture needs no full size compositing
                if (tlEngine.glMode && c.canvas && width > 0) {
                    var room = c.canvas.width / (width * Screen.devicePixelRatio)
                    tlEngine.setPreviewScale(room >= 4 ? 4 : room >= 2 ? 2 : 1)
                }
                tlEngine.setClips(c.clips)
            }

            TimelineEngine {
                id: tlEngine
                onError: function(message) { console.error("Clip Monitor timeline error:", message) }
                Component.onCompleted: {
                    setDecoderPreference(Backend.preferredDecoder)
                    setProjectDir(Backend.getSetting("project/location", ""))
                    Qt.callLater(stage.load)
                }
                onDecoderPreferenceApplied: stage.load()
                onPreviewReady: {
                    if (view.ready || !view.active || totalDuration <= 0) return
                    view.ready = true
                    if (view.keptPosition > 0) seek(Math.round(view.keptPosition))
                    if (view.wantPlay) { view.wantPlay = false; view.play() }
                }
            }
            Connections {
                target: Backend
                function onPreferredDecoderChanged() { tlEngine.setDecoderPreference(Backend.preferredDecoder) }
                function onProxyInstallationChanged() { tlEngine.reloadAssets() }
            }

            GstGLQt6VideoItem {
                id: glItem
                anchors.fill: parent
                visible: tlEngine.glVideoSink
                onItemInitializedChanged: if (itemInitialized) tlEngine.setGLVideoItem(glItem)
                Component.onCompleted: if (itemInitialized) tlEngine.setGLVideoItem(glItem)
                Component.onDestruction: tlEngine.clearGLVideoItem()
            }
            // The native window path: only on Qt's xcb platform.
            Loader {
                anchors.fill: parent
                active: !tlEngine.glVideoSink && Backend.platformName === "xcb"
                sourceComponent: VideoOutput {
                    onWindowIdChanged: {
                        if (windowId === 0) { tlEngine.clearWindowId(); return }
                        tlEngine.setWindowId(windowId)
                        Qt.callLater(tlEngine.refreshVideo)
                    }
                    onSurfaceExposed: tlEngine.refreshVideo()
                }
            }
        }
    }

    Text {
        anchors.centerIn: parent
        visible: view.loading
        text: "Loading timeline…"
        color: "#888888"
        font.pixelSize: 12
    }
}
