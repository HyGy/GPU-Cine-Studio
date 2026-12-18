import QtQuick

// Grab-and-drag scrolling of a Flickable. The Flickable itself stays
// non-interactive: an interactive one would steal clip drags and trims.
// One drag scrolls in one direction only, the one it was started in.
MouseArea {
    id: pan

    property Flickable flickable
    property bool moved: false      // the current/last press became a drag
    property bool vertical: false   // ... along this axis
    signal panStarted()

    property real pressX: 0
    property real pressY: 0
    property real startContentX: 0
    property real startContentY: 0
    // Pointer velocity (px/s), smoothed, for the throw on release
    property real velocityX: 0
    property real velocityY: 0
    property real lastX: 0
    property real lastY: 0
    property double lastTime: 0

    // undefined = no cursor of its own, what lies below keeps its cursor
    cursorShape: pressed && moved ? Qt.ClosedHandCursor : undefined

    function clampTo(value, max) { return Math.max(0, Math.min(value, Math.max(0, max))) }

    function finish() {
        if (flickable) flickable.panning = false
    }

    onPressed: function(mouse) {
        flickable.cancelFlick()
        moved = false
        pressX = lastX = mouse.x
        pressY = lastY = mouse.y
        startContentX = flickable.contentX
        startContentY = flickable.contentY
        velocityX = velocityY = 0
        lastTime = Date.now()
    }

    // Connections, not onPositionChanged: the user of this component has its
    // own onPositionChanged.
    Connections {
        target: pan
        function onPositionChanged(mouse) {
            if (!pan.pressed) return
            if (!pan.moved) {
                if (Math.abs(mouse.x - pan.pressX) < Qt.styleHints.startDragDistance
                        && Math.abs(mouse.y - pan.pressY) < Qt.styleHints.startDragDistance) return
                pan.vertical = Math.abs(mouse.y - pan.pressY) > Math.abs(mouse.x - pan.pressX)
                pan.moved = true
                pan.flickable.panning = true
                pan.panStarted()
            }
            var now = Date.now(), dt = now - pan.lastTime
            if (dt > 0) {
                pan.velocityX = 0.6 * pan.velocityX + 0.4 * (mouse.x - pan.lastX) * 1000 / dt
                pan.velocityY = 0.6 * pan.velocityY + 0.4 * (mouse.y - pan.lastY) * 1000 / dt
                pan.lastX = mouse.x
                pan.lastY = mouse.y
                pan.lastTime = now
            }
            var f = pan.flickable
            if (!pan.vertical) f.contentX = pan.clampTo(pan.startContentX + pan.pressX - mouse.x, f.contentWidth - f.width)
            else f.contentY = pan.clampTo(pan.startContentY + pan.pressY - mouse.y, f.contentHeight - f.height)
        }
    }

    onReleased: {
        finish()
        // Held still before letting go: stay there
        if (!moved || Date.now() - lastTime > 60) return
        var vx = !vertical && Math.abs(velocityX) > 300 ? velocityX : 0
        var vy = vertical && Math.abs(velocityY) > 300 && flickable.contentHeight > flickable.height ? velocityY : 0
        if (vx || vy) flickable.flick(vx, vy)
    }
    onCanceled: finish()
}
