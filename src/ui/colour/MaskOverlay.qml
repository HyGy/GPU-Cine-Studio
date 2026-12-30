import QtQuick
import VideoEditor 1.0

// The object mask over the monitor picture: the mask in colour, with its outline (while the clip
// plays too), and the clicks
// (green + / red -) of this picture. Click = add (or subtract, with the - tool or
// Shift). A point goes away, as if it had never been clicked, with the x tool, with a click
// of the other kind on it (- on a green one, + on a red one) or a right click. `pic` is the picture's rectangle here.
Item {
    id: root
    property var mask: null              // MaskTask
    property string clipId: ""
    property string nodeId: ""
    property rect pic: Qt.rect(0, 0, width, height)
    property real clipPosition: 0        // seconds in the media
    property real ahead: 0               // while it plays: the length of a picture, the masks of the next ones are made before they are due
    property string tool: "add"          // "add" | "subtract" | "delete"
    readonly property bool subtract: tool === "subtract"
    property bool shown: true            // the coloured mask
    property bool clicks: true           // false: only the mask is shown (the Colour workspace)
    property var look: null              // {grow, soft, invert, fine}: as a node uses it

    readonly property var here: mask && nodeId !== "" ? (mask.revision, mask.pointsAt(clipId, nodeId, clipPosition)) : []
    readonly property bool busy: !!mask && nodeId !== "" && (mask.revision, mask.busy(clipId, nodeId, clipPosition))
    readonly property var shot: mask && nodeId !== "" ? (mask.revision, mask.shotAt(clipId, nodeId, clipPosition)) : null
    property int removable: -1           // the point under the mouse that a click would remove
    signal refused(string why)
    readonly property bool tracking: !!mask && mask.tracking && mask.job.clip === clipId && mask.job.node === nodeId
    readonly property bool refining: !!mask && mask.refining && mask.edgeJob.clip === clipId && mask.edgeJob.node === nodeId && !busy && !tracking
    readonly property string trackText: {
        var by = tracking ? MaskTracker : MaskEdges, p = by.progress, s = by.secondsLeft
        return (tracking ? "Tracking the object... " : "Refining the edges... ") + Math.floor(p * 100) + " %"
               + (s < 0 ? "" : s < 90 ? ", about " + Math.max(1, Math.round(s)) + " s left" : ", about " + Math.round(s / 60) + " min left")
    }

    // What the model does, in the picture: from the click until the mask is there.
    property string outcome: ""
    onBusyChanged: {
        outcome = busy || !shot ? "" : shot.error ? shot.error : "Object found"
        if (outcome) outcomeOver.restart()
    }
    onClipPositionChanged: outcome = ""
    onNodeIdChanged: outcome = ""
    Timer { id: outcomeOver; interval: root.shot && root.shot.error ? 6000 : 1500; onTriggered: root.outcome = "" }

    // a ring with a bright part that goes round (drawn once, only turned)
    component Spinner: Item {
        id: spinner
        property real line: 4
        Canvas {
            anchors.fill: parent
            onVisibleChanged: if (visible) requestPaint()
            onPaint: {
                var c = getContext("2d"), m = width / 2, r = m - spinner.line / 2 - 1
                c.reset()
                function arc(from, to, colour, w) { c.beginPath(); c.arc(m, m, r, from, to); c.strokeStyle = colour; c.lineWidth = w; c.stroke() }
                arc(0, 2 * Math.PI, "rgba(0,0,0,0.55)", spinner.line + 2)
                arc(0, 2 * Math.PI, "rgba(255,255,255,0.35)", spinner.line)
                arc(-Math.PI / 2, Math.PI * 0.2, "#3daee9", spinner.line)
            }
        }
        RotationAnimator on rotation { running: spinner.visible; from: 0; to: 360; duration: 900; loops: Animation.Infinite }
    }

    // A few pictures: the new one is made in the background while the last one stays, so that
    // nothing blinks and the picture that plays need not wait. While it plays the next ones are
    // made in advance; when they come too late, the newest that is due is shown.
    Item {
        id: over
        objectName: "maskOverlayImage"
        x: root.pic.x; y: root.pic.y; width: root.pic.width; height: root.pic.height
        visible: root.shown && source !== ""
        function at(t) { return root.mask.url(root.clipId, root.nodeId, t, root.look) }
        readonly property string source: root.mask && root.nodeId !== "" ? (root.mask.revision, at(root.clipPosition)) : ""
        property int front: 0
        readonly property string painted: visible && pictures.itemAt(front) ? String(pictures.itemAt(front).source) : ""
        onSourceChanged: load()
        function load() {
            var i, p, all = []
            for (i = 0; i < pictures.count; i++) { p = pictures.itemAt(i); if (p) all.push(p) }
            if (all.length < pictures.count) return
            if (source === "") { all.forEach(function(p) { p.source = "" }); return }
            var now = root.clipPosition, want = [{ s: source, t: now }]
            for (i = 1; root.ahead > 0 && i <= 2; i++) {
                var s = at(now + i * root.ahead)
                if (s !== "" && want.every(function(w) { return w.s !== s })) want.push({ s: s, t: now + i * root.ahead })
            }
            // what is seen
            var best = all.findIndex(function(p) { return String(p.source) === source && p.status === Image.Ready })
            if (best < 0 && root.ahead > 0)
                all.forEach(function(p, k) { if (p.status === Image.Ready && p.t <= now && now - p.t < 0.5 && (best < 0 || p.t > all[best].t)) best = k })
            if (best >= 0) front = best
            // what is to be made
            want.forEach(function(w) {
                if (all.some(function(p) { return String(p.source) === w.s })) return
                var free = all.find(function(p, k) { return k !== front && p.status !== Image.Loading && want.every(function(o) { return o.s !== String(p.source) }) })
                if (free) { free.t = w.t; free.source = w.s }       // (none: the end of one comes here again)
            })
        }
        Repeater {
            id: pictures
            model: 4
            Image {
                required property int index
                property real t: 0          // the picture of the recording it was made for
                anchors.fill: parent
                visible: over.front === index
                asynchronous: true
                cache: false
                smooth: true
                mipmap: true
                onStatusChanged: if (status !== Image.Loading) Qt.callLater(over.load)
            }
        }
    }

    MouseArea {
        objectName: "maskOverlayMouse"
        enabled: root.clicks
        visible: root.clicks
        x: root.pic.x; y: root.pic.y; width: root.pic.width; height: root.pic.height
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        hoverEnabled: true
        cursorShape: root.removable >= 0 ? Qt.PointingHandCursor : root.tool === "delete" ? Qt.ArrowCursor : Qt.CrossCursor
        function hit(e, r) { return root.here.find(function(h) { return Math.hypot(h.point.x * width - e.x, h.point.y * height - e.y) < r }) }
        // the point that a left click here would remove
        function other(e) {
            var h = hit(e, root.tool === "delete" ? 12 : 8)
            return h && (root.tool === "delete" || h.point.add !== (root.subtract === !!(e.modifiers & Qt.ShiftModifier))) ? h.index : -1
        }
        onPositionChanged: function(e) { root.removable = other(e) }
        onExited: root.removable = -1
        onPressed: function(e) {
            if (!root.mask) return
            if (e.button === Qt.RightButton) {
                var h = hit(e, 10)
                if (h) root.mask.removePoint(root.clipId, root.nodeId, h.index); else e.accepted = false
                return
            }
            var old = other(e)
            root.removable = -1
            if (old >= 0) { root.mask.removePoint(root.clipId, root.nodeId, old); return }
            if (root.tool === "delete") { root.refused("Click a + or - point to delete it."); return }
            var why = root.mask.addPoint(root.clipId, root.nodeId, root.clipPosition, e.x / width, e.y / height, root.subtract === !!(e.modifiers & Qt.ShiftModifier))
            if (why && root.busy) nudge.restart()
            else if (why) root.refused(why)
        }
    }

    Repeater {
        model: root.clicks ? root.here : []
        delegate: Rectangle {
            required property var modelData
            readonly property bool add: modelData.point.add
            objectName: "maskPoint"
            scale: root.removable === modelData.index ? 1.8 : 1
            x: root.pic.x + modelData.point.x * root.pic.width - width / 2
            y: root.pic.y + modelData.point.y * root.pic.height - height / 2
            width: 9; height: 9; radius: 4.5              // small: the object may be small too
            color: add ? "#2fae4e" : "#d8433b"; border.color: "white"; border.width: 1
            Rectangle { anchors.centerIn: parent; width: 5; height: 1; color: "white" }
            Rectangle { anchors.centerIn: parent; width: 1; height: 5; color: "white"; visible: parent.add }
            Spinner {                               // the model is at work
                objectName: "maskBusyRing"
                visible: root.busy && modelData.index === root.here[root.here.length - 1].index
                anchors.centerIn: parent
                width: 56; height: 56; line: 5
            }
        }
    }

    Rectangle {
        id: notice
        objectName: "maskNotice"
        visible: root.clicks && (root.busy || root.tracking || root.refining || root.outcome !== "")
        x: root.pic.x + (root.pic.width - width) / 2
        y: root.pic.y + 14
        width: noticeRow.width + 32; height: noticeRow.height + 18; radius: 6
        color: "#e6202326"
        border.width: 2
        border.color: root.busy || root.tracking || root.refining ? "#3daee9" : root.shot && root.shot.error ? "#da4453" : "#2fae4e"
        Row {
            id: noticeRow
            anchors.centerIn: parent
            spacing: 10
            Spinner { visible: root.busy || root.tracking || root.refining; width: 20; height: 20; line: 3; anchors.verticalCenter: parent.verticalCenter }
            Text {
                objectName: "maskNoticeText"
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, root.pic.width - 90)
                wrapMode: Text.WordWrap
                color: "white"; font.pixelSize: 15; font.bold: true
                text: root.tracking || root.refining ? root.trackText : !root.busy ? root.outcome
                      : root.shot && root.shot.look ? "Refining the mask..."
                      : slow.passed ? "Finding the object... (the first time the model is loaded too)" : "Finding the object..."
            }
        }
        Timer {
            id: slow
            property bool passed: false
            interval: 2000
            running: root.busy
            onRunningChanged: if (running) passed = false
            onTriggered: passed = true
        }
        SequentialAnimation {       // clicked again meanwhile
            id: nudge
            NumberAnimation { target: notice; property: "scale"; to: 1.12; duration: 90 }
            NumberAnimation { target: notice; property: "scale"; to: 1; duration: 160 }
        }
    }
}
