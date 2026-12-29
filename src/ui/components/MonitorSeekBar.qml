import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// Playback bar of a clip monitor (VideoEngine): a bar with a draggable dot,
// click to jump, wheel = one second per notch, "current / length" under it.
// Only one seek is in flight at a time and only the last wanted position is
// kept (no seek queue). Positions are source milliseconds; rangeStart /
// rangeEnd limit the bar to a part of the source.
Column {
    id: bar
    property var engine: null
    property real rangeStart: 0
    property real rangeEnd: -1              // exclusive; -1 = the whole file
    property real frameMs: 40               // the last reachable position is rangeEnd - frameMs
    property bool snapFrames: false         // seek to frame starts only
    property var formatTime: function(ms) { return (ms / 1000).toFixed(2) }
    // In / Out marks (source ms, markEnd exclusive; -1 = not set), see handles
    property real markStart: -1
    property real markEnd: -1
    property string extraText: ""           // shown after the time (In-Out length)
    property var used: []                   // parts used on the timelines (ClipParts.used): one is drawn, more are counted
    signal usedClicked()
    signal markStartDragged(real ms)
    signal markEndDragged(real ms)

    readonly property real lo: rangeStart
    readonly property real hi: rangeEnd >= 0 ? rangeEnd : (engine ? engine.duration : 0)
    readonly property real length: Math.max(0, hi - lo)
    readonly property bool usable: !!engine && engine.currentFile !== "" && length > 0
    // the dot: the wanted position while a seek is pending, else the engine's
    readonly property real shownMs: clampMs((track.pressed || wantMs >= 0) && lastMs >= 0 ? lastMs
                                            : (engine ? engine.position : 0))
    readonly property bool busy: pump.running || track.pressed

    property real wantMs: -1                // next seek to send
    property real lastMs: -1                // last asked position
    property real sentAt: 0
    property bool resume: false             // play again after the drag

    spacing: 1

    function clampMs(ms) { return Math.max(lo, Math.min(Math.max(lo, hi - frameMs), ms)) }
    function msAt(x) { return lo + Math.max(0, Math.min(1, x / Math.max(1, track.width))) * length }
    function xAt(ms) { return length > 0 ? (ms - lo) / length * track.width : 0 }

    function seekTo(ms) {
        if (!engine || engine.currentFile === "") return
        // a file still loading (no duration yet) is waited for, in step()
        if (!pump.running) sentAt = Date.now()
        ms = hi > 0 ? clampMs(ms) : Math.max(0, ms)
        // the start of the frame there, rounded up: the picture and the frame
        // computed from the position then always agree
        if (snapFrames) ms = Math.ceil(Math.floor(ms / frameMs + 1e-6) * frameMs - 1e-6)
        lastMs = wantMs = ms
        step()
    }
    function reset() { wantMs = lastMs = -1; resume = false; pump.stop() }
    function step() {
        if (!engine) { reset(); return }
        // (a seek that never completes must not block the bar for good)
        var loading = engine.duration <= 0
        if ((loading || engine.isBusy()) && Date.now() - sentAt < (loading ? 10000 : 1000)) { pump.start(); return }
        if (wantMs >= 0) {
            engine.seekExact(Math.round(wantMs))
            sentAt = Date.now()
            wantMs = -1
            pump.start()
            return
        }
        if (resume && !track.pressed) { resume = false; engine.play() }
        if (!resume) pump.stop()
    }
    Timer { id: pump; interval: 15; repeat: true; onTriggered: bar.step() }
    Connections {
        target: bar.engine
        ignoreUnknownSignals: true
        function onCurrentFileChanged() { bar.reset() }
    }

    Item {
        width: bar.width
        height: 16

        Rectangle {
            id: groove
            anchors.verticalCenter: parent.verticalCenter
            x: 7
            width: parent.width - 14
            height: 4
            radius: 2
            color: "#555555"
            Rectangle {
                width: bar.usable ? bar.xAt(bar.shownMs) : 0
                height: parent.height
                radius: 2
                color: "#4a9eff"
            }
            Rectangle {
                objectName: "seekBarUsed"
                readonly property var part: bar.used.length === 1 ? bar.used[0] : null
                visible: bar.usable && part !== null
                x: part ? bar.xAt(part.off * 1000) : 0
                width: part ? Math.max(2, Math.min(parent.width, bar.xAt((part.off + part.len) * 1000)) - x) : 0
                y: parent.height + 1
                height: 3
                radius: 1
                color: "#5fbf8f"
            }
            Rectangle {
                objectName: "seekBarRange"
                visible: bar.usable && (bar.markStart >= 0 || bar.markEnd >= 0)
                x: bar.xAt(bar.markStart >= 0 ? bar.markStart : bar.lo)
                width: Math.max(2, bar.xAt(bar.markEnd >= 0 ? bar.markEnd : bar.hi) - x)
                y: -3
                height: parent.height + 6
                color: "#80f0b030"
            }
        }

        MouseArea {
            id: track
            objectName: "seekBarTrack"
            x: groove.x
            width: groove.width
            height: parent.height
            enabled: bar.usable
            preventStealing: true
            onPressed: function(mouse) {
                if (bar.engine.playing) bar.resume = true
                // also brings a stopped pipeline back to a shown frame
                bar.engine.pause()
                bar.seekTo(bar.msAt(mouse.x))
            }
            onPositionChanged: function(mouse) { if (pressed) bar.seekTo(bar.msAt(mouse.x)) }
            onReleased: bar.step()
            onCanceled: bar.step()
        }

        Rectangle {
            objectName: "seekBarDot"
            x: groove.x + (bar.usable ? bar.xAt(bar.shownMs) : 0) - width / 2
            anchors.verticalCenter: parent.verticalCenter
            width: 12
            height: 12
            radius: 6
            color: track.pressed ? "#ffffff" : bar.usable ? "#4a9eff" : "#666666"
            border.color: "#ffffff"
            border.width: 1
        }

        // In / Out handles: brackets above the dot's lane, draggable
        Repeater {
            model: [false, true]
            delegate: Item {
                id: handle
                required property bool modelData
                readonly property real value: modelData ? bar.markEnd : bar.markStart
                objectName: modelData ? "seekBarOut" : "seekBarIn"
                visible: bar.usable && value >= 0
                x: groove.x + bar.xAt(value) - (modelData ? 0 : width)
                width: 7
                height: parent.height
                Rectangle { x: handle.modelData ? 0 : 4; width: 3; height: parent.height; color: "#f0b030" }
                Rectangle { y: 0; width: parent.width; height: 2; color: "#f0b030" }
                Rectangle { y: parent.height - 2; width: parent.width; height: 2; color: "#f0b030" }
                MouseArea {
                    anchors.fill: parent
                    anchors.margins: -2
                    preventStealing: true
                    cursorShape: Qt.SizeHorCursor
                    function send(mouse) {
                        var ms = bar.msAt(mapToItem(track, mouse.x, mouse.y).x)
                        if (handle.modelData) bar.markEndDragged(ms); else bar.markStartDragged(ms)
                    }
                    onPressed: function(mouse) {
                        if (bar.engine.playing) bar.engine.pause()
                    }
                    onPositionChanged: function(mouse) { if (pressed) send(mouse) }
                }
            }
        }

        // the wheel also over the dot and the handles
        WheelStep {
            slider: bar.usable ? parent : null
            enabled: bar.usable
            onStepped: function(n) { bar.seekTo(bar.shownMs + n * 1000) }
        }
    }

    Item {
        width: bar.width
        height: 14
        Text {
            objectName: "seekBarParts"
            visible: bar.usable && bar.used.length > 0
            anchors { right: parent.right; rightMargin: 7; verticalCenter: parent.verticalCenter }
            text: bar.used.length === 1 ? "used" : bar.used.length + " parts"
            color: partsArea.containsMouse ? "white" : "#5fbf8f"
            font.pixelSize: 11
            font.underline: partsArea.containsMouse
            MouseArea { id: partsArea; anchors.fill: parent; anchors.margins: -3; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: bar.usedClicked() }
            ToolTip.visible: partsArea.containsMouse
            ToolTip.delay: 500
            ToolTip.text: (bar.used.length === 1 ? "The green part is used on a timeline." : bar.used.length + " different parts of this file are used on the timelines.")
                          + "\nClick: show it in Virtual"
        }
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 6
            Text {
                objectName: "clipMonitorTimecode"
                anchors.verticalCenter: parent.verticalCenter
                text: bar.formatTime(bar.usable ? bar.shownMs - bar.lo : 0)
                color: bar.usable ? "#4a9eff" : "#666666"
                font.pixelSize: 12
                font.family: "Monospace"
                font.bold: true
            }
            Text {
                objectName: "clipMonitorDuration"
                anchors.verticalCenter: parent.verticalCenter
                visible: bar.usable
                text: "/ " + bar.formatTime(bar.length)
                color: "#888888"
                font.pixelSize: 11
                font.family: "Monospace"
            }
            Text {
                objectName: "clipMonitorSelection"
                anchors.verticalCenter: parent.verticalCenter
                visible: bar.extraText !== ""
                text: bar.extraText
                color: "#f0b030"
                font.pixelSize: 11
                font.family: "Monospace"
            }
        }
    }
}
