import QtQuick

// The object mask over the monitor picture: the mask in colour and the clicks
// (green + / red -) of this picture. Click = add (or subtract, with the - tool or
// Shift), right click on a point = remove it. `pic` is the picture's rectangle here.
Item {
    id: root
    property var mask: null              // MaskSample
    property string clipId: ""
    property string nodeId: ""
    property rect pic: Qt.rect(0, 0, width, height)
    property real clipPosition: 0        // seconds in the media
    property bool subtract: false
    property bool shown: true            // the coloured mask

    readonly property var m: mask && nodeId !== "" ? (mask.revision, mask.mask(clipId, nodeId)) : null
    readonly property var here: mask && nodeId !== "" ? (mask.revision, mask.pointsAt(clipId, nodeId, clipPosition)) : []
    readonly property bool covered: !!mask && nodeId !== "" && (mask.revision, mask.covers(clipId, nodeId, clipPosition))

    Canvas {
        id: cv
        objectName: "maskOverlayCanvas"
        x: root.pic.x; y: root.pic.y; width: root.pic.width; height: root.pic.height
        opacity: 0.5
        visible: root.shown && root.covered
        property var m: root.m
        onMChanged: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onVisibleChanged: if (visible) requestPaint()
        // SAMPLE: a soft disc around every click stands for the object
        onPaint: {
            var c = getContext("2d"); c.reset()
            if (!m || !m.points.length) return
            var r = height * 0.11 * (1 + m.grow / 60), s = Math.max(0.02, m.soft / 100)
            if (m.invert) { c.fillStyle = "#28c8ff"; c.fillRect(0, 0, width, height) }
            var disc = function(p, add) {
                var x = p.x * width, y = p.y * height, g = c.createRadialGradient(x, y, r * (1 - s), x, y, r)
                g.addColorStop(0, "rgba(40,200,255,1)"); g.addColorStop(1, "rgba(40,200,255,0)")
                c.globalCompositeOperation = add !== m.invert ? "source-over" : "destination-out"
                c.fillStyle = g; c.beginPath(); c.arc(x, y, r, 0, Math.PI * 2); c.fill()
            }
            m.points.forEach(function(p) { if (p.add) disc(p, true) })
            m.points.forEach(function(p) { if (!p.add) disc(p, false) })
        }
    }

    MouseArea {
        objectName: "maskOverlayMouse"
        x: root.pic.x; y: root.pic.y; width: root.pic.width; height: root.pic.height
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        cursorShape: Qt.CrossCursor
        onPressed: function(e) {
            if (!root.mask || root.mask.running) return
            if (e.button === Qt.RightButton) {
                var hit = root.here.find(function(h) { return Math.hypot(h.point.x * width - e.x, h.point.y * height - e.y) < 10 })
                if (hit) root.mask.removePoint(root.clipId, root.nodeId, hit.index); else e.accepted = false
                return
            }
            root.mask.addPoint(root.clipId, root.nodeId, root.clipPosition, e.x / width, e.y / height, root.subtract === !!(e.modifiers & Qt.ShiftModifier))
        }
    }

    Repeater {
        model: root.here
        delegate: Rectangle {
            required property var modelData
            readonly property bool add: modelData.point.add
            objectName: "maskPoint"
            x: root.pic.x + modelData.point.x * root.pic.width - width / 2
            y: root.pic.y + modelData.point.y * root.pic.height - height / 2
            width: 16; height: 16; radius: 8
            color: add ? "#2fae4e" : "#d8433b"; border.color: "white"; border.width: 1
            Rectangle { anchors.centerIn: parent; width: 8; height: 2; color: "white" }
            Rectangle { anchors.centerIn: parent; width: 2; height: 8; color: "white"; visible: parent.add }
        }
    }
}
