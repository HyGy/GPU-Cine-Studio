import QtQuick

// The WheelHandler to use in this program: it also hears the touchpad (two fingers). A plain
// WheelHandler only hears devices that are a mouse, so on a notebook nothing happened.
// A touchpad sends many small amounts where a mouse sends whole notches of 120: scroll by
// amount(event); what goes in steps (zoom, height) by notches(event).
WheelHandler {
    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
    property real rest: 0

    // up / down or sideways, whichever is more (two fingers never move quite straight)
    function amount(event) {
        var x = event.angleDelta.x, y = event.angleDelta.y
        return Math.abs(x) > Math.abs(y) ? x : y
    }
    // whole notches since the last one, signed; mostly 0 on a touchpad
    function notches(event) {
        var d = amount(event)
        if (rest * d < 0) rest = 0
        rest += d
        var n = rest > 0 ? Math.floor(rest / 120) : Math.ceil(rest / 120)
        rest -= n * 120
        return n
    }
}
