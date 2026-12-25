import QtQuick
import "ColourMath.js" as CM

// One colour wheel: a Cb/Cr disc with a draggable dot. (u, v) in the unit disc
// come in (derived from the stored R/G/B by the owner), a drag goes out as
// moved(u, v) between gestureStarted/gestureFinished: relative to where the dot is,
// with Shift the dot jumps to the pointer (Resolve). Double-click resets.
Item {
    id: root

    property real u: 0
    property real v: 0
    property bool active: false          // dragging

    signal gestureStarted()
    signal moved(real u, real v)
    signal gestureFinished()
    signal resetRequested()

    implicitWidth: 96
    implicitHeight: 96
    // the master on the outer ring: where the light arc ends, in half turns clockwise from the bottom
    property real masterTurn: 0
    onMasterTurnChanged: disc.requestPaint()
    width: implicitWidth
    height: implicitHeight

    readonly property real radius: Math.min(width, height) / 2 - 10

    Canvas {
        id: disc
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        Component.onCompleted: requestPaint()
        onPaint: {
            var ctx = getContext("2d")
            ctx.reset()
            var cx = width / 2, cy = height / 2, r = root.radius
            // outer ring: dark track + the master arc
            var R = Math.min(width, height) / 2 - 4.5
            ctx.strokeStyle = "#0c0d0f"; ctx.lineWidth = 8
            ctx.beginPath(); ctx.arc(cx, cy, R, 0, Math.PI * 2); ctx.stroke()
            var head = Math.PI * (0.5 + Math.max(-1, Math.min(1.9, root.masterTurn))), n = 30
            ctx.lineWidth = 3
            for (var k = 0; k < n; k++) {                // half a turn long, fading out behind its end
                ctx.strokeStyle = "rgba(214,216,220," + ((k + 1) / n).toFixed(3) + ")"
                ctx.lineCap = k === n - 1 ? "round" : "butt"
                ctx.beginPath(); ctx.arc(cx, cy, R, head - Math.PI * (n - k) / n, head - Math.PI * (n - k - 1) / n + (k < n - 1 ? 0.01 : 0)); ctx.stroke()
            }
            ctx.beginPath()
            ctx.arc(cx, cy, r, 0, Math.PI * 2)
            ctx.closePath()
            ctx.save()
            ctx.clip()
            // Hue ring: conical gradient, one stop per 20 degrees (angle 0 = right = +Cb). Qt's conical
            // gradient runs counter-clockwise on screen, so stop t lies at t*360 deg upwards from the right:
            // up = +Cr (red / magenta), as the puck maps it and as in Resolve.
            var g = ctx.createConicalGradient(cx, cy, 0)
            for (var i = 0; i <= 18; i++)
                g.addColorStop(i / 18, CM.ringColor(i / 18 * Math.PI * 2, 1.0))
            ctx.fillStyle = g
            ctx.fillRect(0, 0, width, height)
            // Resolve look: only a thin vivid hue band at the rim, the inside dark
            ctx.fillStyle = "rgba(27,28,31,0.87)"
            ctx.beginPath(); ctx.arc(cx, cy, r * 0.9, 0, Math.PI * 2); ctx.fill()
            ctx.restore()
            ctx.strokeStyle = "#202326"
            ctx.lineWidth = 1.5
            ctx.beginPath()
            ctx.arc(cx, cy, r, 0, Math.PI * 2)
            ctx.stroke()
            // Cross hair
            ctx.strokeStyle = "rgba(255,255,255,0.28)"
            ctx.lineWidth = 1
            ctx.beginPath()
            ctx.moveTo(cx - r, cy); ctx.lineTo(cx + r, cy)
            ctx.moveTo(cx, cy - r); ctx.lineTo(cx, cy + r)
            ctx.stroke()
        }
    }

    // The dot; clamped into the disc for display (typed values may lie outside).
    Rectangle {
        id: dot
        width: 8; height: 8; radius: 4
        color: root.active ? "white" : "#f0f0f0"
        border.color: "#101010"
        border.width: 1
        readonly property real len: Math.sqrt(root.u * root.u + root.v * root.v)
        readonly property real k: len > 1 ? 1 / len : 1
        x: root.width / 2 + root.u * k * root.radius - width / 2
        y: root.height / 2 - root.v * k * root.radius - height / 2
    }

    MouseArea {
        anchors.fill: parent
        preventStealing: true
        property bool begun: false
        function uv(mx, my) {
            var u = (mx - root.width / 2) / root.radius
            var v = -(my - root.height / 2) / root.radius
            return [u, v]
        }
        property var from: [0, 0]            // dot minus pointer when the drag began
        onPressed: function(mouse) {
            begun = false
            var p = uv(mouse.x, mouse.y)
            from = mouse.modifiers & Qt.ShiftModifier ? [0, 0] : [root.u * dot.k - p[0], root.v * dot.k - p[1]]
        }
        onPositionChanged: function(mouse) {
            if (!pressed) return
            if (!begun) { begun = true; root.active = true; root.gestureStarted() }
            var p = uv(mouse.x, mouse.y)
            var u = p[0] + from[0], v = p[1] + from[1], l = Math.max(1, Math.sqrt(u * u + v * v))
            root.moved(u / l, v / l)
        }
        onReleased: finish()
        onCanceled: finish()
        function finish() {
            if (!begun) return
            begun = false
            root.active = false
            root.gestureFinished()
        }
        onDoubleClicked: root.resetRequested()
    }
}
