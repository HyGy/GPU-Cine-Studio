import QtQuick

// Keeps the PAUSED monitor in step with a colour control that is being
// dragged (wheels, sliders, curve points - one shared helper, used by
// NodeInspector). A paused pipeline does not repaint when a filter property
// changes, so a same-position seek re-renders the held frame. request() asks
// for a refresh with the newest value; at most ONE seek is in flight - the next
// one starts only after the previous frame was shown (engine.isSeeking() is
// false again), so a slow gradegraph (CPU mode ~70 ms/frame) never piles seeks
// up and the monitor still follows the drag continuously. flush() = the final
// refresh with the exact end value (release, typed value, cancel): it runs
// after any refresh still in flight.
QtObject {
    id: lr

    property var engine: null
    property bool pending: false
    property bool inFlight: false
    property int refreshCount: 0          // seeks issued (test seam)
    property double startedAt: 0

    function request() { pending = true; kick() }
    function flush() { pending = true; kick() }

    function kick() {
        if (inFlight || !pending || !engine || engine.playing) return
        pending = false
        inFlight = true
        startedAt = Date.now()
        refreshCount++
        engine.seek(engine.position)
        poll.restart()
    }

    property Timer poll: Timer {
        interval: 15
        repeat: true
        onTriggered: {
            // a refresh that never completes (pipeline gone) must not block later ones
            if (lr.engine && lr.engine.isSeeking() && Date.now() - lr.startedAt < 2000) return
            lr.inFlight = false
            stop()
            lr.kick()
        }
    }
}
