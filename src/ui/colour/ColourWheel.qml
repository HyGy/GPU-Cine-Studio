import QtQuick
import "ColourMath.js" as CM

// One colour wheel: a Cb/Cr disc with a draggable dot. (u, v) in the unit disc
// come in (derived from the stored R/G/B by the owner), a drag goes out as
// moved(u, v) between gestureStarted/gestureFinished. Double-click resets.
Item {
    id: root

    property real u: 0
    property real v: 0
    property bool active: false          // dragging

    signal gestureStarted()
    signal moved(real u, real v)
    signal gestureFinished()
    signal resetRequested()

    implicitWidth: 128
    implicitHeight: 128
    // master level 0..1 along the outer ring (the grey arc, from the lower left)
    property real masterNorm: 0.5
    onMasterNormChanged: disc.requestPaint()
    width: implicitWidth
    height: implicitHeight

    readonly property real radius: Math.min(width, height) / 2 - 14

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
            var R = Math.min(width, height) / 2 - 5
            ctx.lineCap = "round"
            ctx.strokeStyle = "#0f1012"; ctx.lineWidth = 9
            ctx.beginPath(); ctx.arc(cx, cy, R, 0, Math.PI * 2); ctx.stroke()
            ctx.strokeStyle = "#a3a8ae"; ctx.lineWidth = 3
            var a0 = Math.PI * 0.75, sweep = Math.max(0.02, Math.min(1, root.masterNorm)) * Math.PI * 1.5
            ctx.beginPath(); ctx.arc(cx, cy, R, a0, a0 + sweep); ctx.stroke()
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
            // Washed out towards the centre.
            var rg = ctx.createRadialGradient(cx, cy, 0, cx, cy, r)
            rg.addColorStop(0, "rgba(110,110,110,1)")
            rg.addColorStop(0.15, "rgba(110,110,110,0.92)")
            rg.addColorStop(1, "rgba(110,110,110,0.30)")
            ctx.fillStyle = rg
            ctx.fillRect(0, 0, width, height)
            ctx.restore()
            ctx.strokeStyle = "#202326"
            ctx.lineWidth = 1.5
            ctx.beginPath()
            ctx.arc(cx, cy, r, 0, Math.PI * 2)
            ctx.stroke()
            // Cross hair
            ctx.strokeStyle = "rgba(255,255,255,0.18)"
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
        width: 10; height: 10; radius: 5
        color: root.active ? "white" : "#f0f0f0"
        border.color: "#101010"
        border.width: 1.5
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
            var l = Math.sqrt(u * u + v * v)
            if (l > 1) { u /= l; v /= l }
            return [u, v]
        }
        onPressed: begun = false
        onPositionChanged: function(mouse) {
            if (!pressed) return
            if (!begun) { begun = true; root.active = true; root.gestureStarted() }
            var p = uv(mouse.x, mouse.y)
            root.moved(p[0], p[1])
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
