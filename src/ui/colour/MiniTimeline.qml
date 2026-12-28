import QtQuick
import "../components"

// Thin overview of the project (Colour tab): one lane per video track, clips
// as rectangles, the playhead. Click / drag = seek. Clips cannot be moved or
// trimmed here - the Colour tab is for navigation and grading only.
Rectangle {
    id: root

    property var clipList: null
    property var timelineEngine: null
    property var timelinePanel: null

    color: "#1a1c1f"
    border.color: "#101113"
    clip: true

    signal wheeled(real delta)           // the pictures above scroll: the whole project is always seen here
    ScrollWheel { id: miniWheel; onWheel: function(event) { root.wheeled(miniWheel.amount(event)) } }

    readonly property real total: Math.max(1, clipList ? Math.max(clipList.totalSeconds, timelineEngine ? timelineEngine.totalDuration / 1000.0 : 0) : 1)
    readonly property int lanes: Math.max(1, clipList ? clipList.videoTrackCount : 1)
    readonly property real laneH: Math.max(3, Math.min(12, (height - 6) / lanes))
    readonly property real pps: (width - 8) / total

    function secAt(x) { return Math.max(0, Math.min(total, (x - 4) / pps)) }

    Repeater {
        model: root.clipList ? root.clipList.model : null
        delegate: Rectangle {
            id: bar
            required property string clipId
            required property int trackRow
            required property real start
            required property real dur
            required property bool graded
            required property string kind
            readonly property bool selected: root.timelinePanel && root.timelinePanel.selectedClipId === clipId
            x: 4 + start * root.pps
            y: 3 + trackRow * root.laneH
            width: Math.max(2, dur * root.pps - 1)
            height: root.laneH - 1
            radius: 1
            color: kind === "title" ? "#7a5aa6" : kind === "timeline" ? "#6a5a9e" : "#3d6c99"
            border.color: selected ? "#ffffff" : "transparent"
            border.width: selected ? 1 : 0
            // graded: a bright stripe along the lower edge
            Rectangle {
                visible: bar.graded
                anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                height: Math.max(2, parent.height / 3)
                color: "#ffb347"
            }
        }
    }

    // playhead
    Rectangle {
        id: head
        objectName: "miniPlayhead"
        width: 2
        height: parent.height
        color: "#ff4d4d"
        x: 4 + (root.timelineEngine ? root.timelineEngine.position / 1000.0 : 0) * root.pps - 1
    }

    MouseArea {
        id: area
        objectName: "miniTimelineArea"
        anchors.fill: parent
        preventStealing: true
        property real pendingMs: -1
        function ms(x) { return Math.round(root.secAt(x) * 1000) }
        onPressed: function(mouse) {
            pendingMs = -1
            if (root.timelineEngine) root.timelineEngine.seek(ms(mouse.x))
            throttle.start()
        }
        onPositionChanged: function(mouse) { if (pressed) pendingMs = ms(mouse.x) }
        onReleased: function(mouse) {
            throttle.stop()
            if (root.timelineEngine) root.timelineEngine.seek(ms(mouse.x))
            pendingMs = -1
        }
        onCanceled: { throttle.stop(); pendingMs = -1 }
        // Same throttled "fast" scrub as the timeline ruler.
        Timer {
            id: throttle
            interval: 120
            repeat: true
            onTriggered: {
                if (!area.pressed) { stop(); return }
                if (area.pendingMs < 0 || !root.timelineEngine) return
                root.timelineEngine.seek(area.pendingMs, true)
                area.pendingMs = -1
            }
        }
    }
}
