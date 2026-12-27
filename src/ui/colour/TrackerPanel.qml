import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "GradeKeys.js" as GK
import "WindowTrack.js" as WT

// Tracker palette (Resolve: Tracker - Window): the selected window follows what is
// in it. The buttons track from the playhead; the graph shows what was found over
// the clip, a click in it moves the playhead. The work: WindowTrackTask.
Item {
    id: root
    property var store: null
    property var task: null
    property var timelineEngine: null
    property string clipId: ""
    property string nodeId: ""

    readonly property var wins: store && nodeId !== "" ? (store.revision, store.windows(clipId, nodeId)) : []
    readonly property int sel: store && nodeId !== "" ? (store.revision, store.selectedWindow(clipId, nodeId)) : -1
    // as stored: with the keyframes of the track
    readonly property var stored: {
        if (!store || !task || !task.timelinePanel || sel < 0) return null
        store.revision
        var n = task.node(clipId, nodeId), ws = n && n.params ? n.params.windows || [] : []
        return ws[sel] || null
    }
    readonly property var track: stored && stored.track ? stored.track : null
    readonly property var media: task && task.timelinePanel && clipId !== "" ? (task.timelinePanel.effectsRevision, task.media(clipId)) : ({ why: "" })
    readonly property real clipPosition: timelineEngine && media.path ? (timelineEngine.position / 1000 - media.start) * media.speed + media.from : 0
    readonly property bool inClip: !!media.path && clipPosition >= media.from - 0.001 && clipPosition < media.to
    readonly property bool ready: !!task && !task.running && !!stored && inClip
    property string note: ""
    onClipIdChanged: note = ""
    onNodeIdChanged: note = ""

    property var axes: ({ pan: true, tilt: true, zoom: true, rotate: true })
    function start(direction, oneFrame) {
        note = ""
        var r = task.start({ clipId: clipId, nodeId: nodeId, window: sel, at: clipPosition, direction: direction, oneFrame: oneFrame,
                             pan: axes.pan, tilt: axes.tilt, zoom: axes.zoom, rotate: axes.rotate })
        if (r.error) note = r.error.message
    }
    Connections {
        target: root.task
        function onDone(r) {
            if (!root.visible) return
            root.note = r.message
            // one frame at a time: on to the frame just tracked
            if (r.ok && r.oneFrame) {
                var end = Math.abs(r.to - root.timelineEngine.position / 1000) > Math.abs(r.from - root.timelineEngine.position / 1000) ? r.to : r.from
                root.timelineEngine.seek(Math.round(end * 1000), true)
            }
        }
    }

    component Tool: Rectangle {
        id: tool
        property string kind: ""
        property string tip: ""
        signal clicked()
        width: 30; height: 24; radius: 3
        color: tma.containsMouse && enabled ? "#3a3e44" : "#2d3035"; border.color: "#46494e"
        opacity: enabled ? 1 : 0.4
        ToolGlyph { anchors.centerIn: parent; width: 13; height: 13; kind: tool.kind; tint: "#e8eaed" }
        MouseArea { id: tma; anchors.fill: parent; hoverEnabled: true; onClicked: tool.clicked() }
        ToolTip.visible: tma.containsMouse; ToolTip.delay: 500; ToolTip.text: tip
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 6
        Flow {
            Layout.fillWidth: true
            spacing: 4
            Tool { objectName: "trackPrevious"; kind: "trackPrevious"; enabled: root.ready; tip: "Track one frame back"; onClicked: root.start("reverse", true) }
            Tool { objectName: "trackReverse"; kind: "trackReverse"; enabled: root.ready; tip: "Track back to the clip's start"; onClicked: root.start("reverse", false) }
            Tool { objectName: "trackStop"; kind: "trackStop"; enabled: !!root.task && root.task.running; tip: "Stop: what was tracked so far stays"; onClicked: Tracker.stop() }
            Tool { objectName: "trackBoth"; kind: "trackBoth"; enabled: root.ready; tip: "Track forward to the end and back to the start"; onClicked: root.start("both", false) }
            Tool { objectName: "trackForward"; kind: "trackForward"; enabled: root.ready; tip: "Track forward to the clip's end"; onClicked: root.start("forward", false) }
            Tool { objectName: "trackNext"; kind: "trackNext"; enabled: root.ready; tip: "Track one frame forward"; onClicked: root.start("forward", true) }
            Item { width: 6; height: 1 }
            Repeater {
                model: [["pan", "Pan", "#ff6a5e"], ["tilt", "Tilt", "#5dd06a"], ["zoom", "Zoom", "#5db2ff"], ["rotate", "Rotate", "#e5c04a"]]
                delegate: CheckBox {
                    required property var modelData
                    objectName: "trackAxis_" + modelData[0]
                    implicitHeight: 24
                    font.pixelSize: 11
                    text: modelData[1]
                    checked: root.axes[modelData[0]]
                    palette.windowText: modelData[2]
                    onToggled: { var a = {}; for (var k in root.axes) a[k] = root.axes[k]; a[modelData[0]] = checked; root.axes = a }
                }
            }
            Button {
                objectName: "trackClear"
                text: "Clear"
                implicitHeight: 24
                font.pixelSize: 11
                enabled: !!root.track && !!root.task && !root.task.running
                onClicked: { root.note = ""; root.task.clear(root.clipId, root.nodeId, root.sel) }
                ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Remove the track of this window"
            }
        }
        Text {
            objectName: "trackNote"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font.pixelSize: 11
            color: root.note !== "" ? "#e8b04a" : "#aeb3b9"
            text: root.task && root.task.running ? "Tracking... " + Math.round(Tracker.progress * 100) + " %"
                  : root.note !== "" ? root.note
                  : root.nodeId === "" ? "Select a node."
                  : root.media.why ? root.media.why
                  : !root.stored ? (root.wins.length ? "Select a window (Window palette)." : "This node has no window: add one in the Window palette, around what should be followed.")
                  : !root.inClip ? "Move the playhead into the clip."
                  : (root.stored.name || "Window") + (root.track ? "" : ": put it around the object on this frame, then track.")
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 40
            color: "#1a1c1f"; border.color: "#35383d"
            Canvas {
                id: graph
                objectName: "trackGraph"
                anchors.fill: parent; anchors.margins: 1
                readonly property var span: root.media.path ? [root.media.from, root.media.to] : [0, 1]
                property var t: root.track
                onTChanged: requestPaint()
                onSpanChanged: requestPaint()
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()
                function px(s) { return (s - span[0]) / Math.max(0.001, span[1] - span[0]) * width }
                onPaint: {
                    var c = getContext("2d"); c.reset()
                    c.strokeStyle = "#2c2f34"; c.lineWidth = 1
                    c.beginPath(); c.moveTo(0, height / 2); c.lineTo(width, height / 2); c.stroke()
                    var r = WT.range(t)
                    if (!r) return
                    c.fillStyle = "#3d6fa8"; c.fillRect(px(r[0]), height - 4, Math.max(2, px(r[1]) - px(r[0])), 3)
                    var cols = { x: "#ff6a5e", y: "#5dd06a", s: "#5db2ff", r: "#e5c04a" }
                    // pan / tilt in %, size in % of its own, degrees: one scale for all four
                    var val = function(n, v) { return n === "s" ? (v - 1) * 100 : v }
                    var max = 1
                    WT.NAMES.forEach(function(n) { t[n].kf.forEach(function(k) { max = Math.max(max, Math.abs(val(n, k.v))) }) })
                    WT.NAMES.forEach(function(n) {
                        c.strokeStyle = cols[n]; c.lineWidth = 1.3
                        c.beginPath()
                        t[n].kf.forEach(function(k, i) {
                            var x = px(k.t), y = height / 2 - val(n, k.v) / max * (height / 2 - 7)
                            if (i) c.lineTo(x, y); else c.moveTo(x, y)
                        })
                        c.stroke()
                    })
                }
            }
            Rectangle { visible: root.inClip; x: 1 + graph.px(root.clipPosition); y: 1; width: 1; height: parent.height - 2; color: "#ff5a4a" }
            MouseArea {
                anchors.fill: graph
                enabled: !!root.media.path
                function go(x) {
                    var m = root.media, s = m.from + Math.max(0, Math.min(1, x / width)) * (m.to - m.from)
                    root.timelineEngine.seek(Math.round((m.start + (Math.min(s, m.to - 0.02) - m.from) / m.speed) * 1000), true)
                }
                onPressed: function(e) { go(e.x) }
                onPositionChanged: function(e) { if (pressed) go(e.x) }
            }
        }
    }
}
