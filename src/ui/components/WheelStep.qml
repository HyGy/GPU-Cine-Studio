import QtQuick
import QtQuick.Controls

// Mouse wheel for a slider-like control: declare it INSIDE the control.
//
//   Slider { WheelStep { } }                       // a plain Qt Quick Slider: moves it, emits moved()
//   Item   { WheelStep { onStepped: function(n) { ... } } }   // custom control: n = notches (Shift: x0.1)
//
// One wheel notch = one `step`: the control's stepSize when it has one, else 1 unit on
// ranges of 100 or more, else 1/100 of the range. Shift = a tenth of that. A burst of
// notches is ONE gesture: wheelStarted() before its first notch, wheelFinished() once
// the wheel was idle for `idleMs`, so an owner with an undo gesture opens it on the
// first and commits on the last (a drag's press / release). For a Qt Slider the value is
// set through increase()/decrease() (a QML assignment would break the owner's binding)
// and moved() is emitted like a drag does.
MouseArea {
    id: wh
    anchors.fill: parent
    acceptedButtons: Qt.NoButton       // only the wheel: presses and hovers go to what is underneath

    property Item slider: parent        // the control; a Qt Slider is moved here, others only get stepped()
    property real step: 0               // 0 = automatic (see above)
    property int idleMs: 400
    readonly property bool active: idle.running   // a wheel burst is in progress

    signal wheelStarted()
    signal stepped(real notches)        // signed, fractional on smooth wheels, Shift already applied
    signal wheelFinished()

    // the automatic step for a range (custom controls use it too)
    function autoStep(from, to, stepSize) {
        if (stepSize > 0) return stepSize
        var r = to - from
        return r >= 100 ? 1 : r / 100
    }

    enabled: slider ? slider.enabled : true

    // (a MouseArea, not a WheelHandler: a WheelHandler on a plain Item inside a Flickable did not get the wheel in the app)
    onWheel: function(ev) {
        ev.accepted = true
        var dy = ev.angleDelta.y !== 0 ? ev.angleDelta.y : ev.angleDelta.x
        if (dy === 0) return
        var n = dy / 120 * ((ev.modifiers & Qt.ShiftModifier) ? 0.1 : 1)
        if (!idle.running) wh.wheelStarted()
        idle.restart()
        if (slider && slider.increase !== undefined && slider.moved !== undefined) {
            var s = wh.step > 0 ? wh.step : wh.autoStep(slider.from, slider.to, slider.stepSize)
            var old = slider.stepSize
            slider.stepSize = s * Math.abs(n)
            if (n > 0) slider.increase(); else slider.decrease()
            slider.stepSize = old
            slider.moved()
        }
        wh.stepped(n)
    }

    property Timer idleTimer: Timer {
        id: idle
        interval: wh.idleMs
        onTriggered: wh.wheelFinished()
    }
}
