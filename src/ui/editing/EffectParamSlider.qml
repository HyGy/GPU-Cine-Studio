import QtQuick
import QtQuick.Controls
import "../components"

// A single numeric effect parameter, wired with the SAME undo-gesture
// idiom as TimelineClip.qml's trim handles: press captures an undo
// checkpoint and the gesture only pushes LIVE values straight to GES
// (TimelineEngine::setClipEffectParam()) without touching clipsModel, so
// dragging is cheap and never re-triggers a GES rebuild per frame.
// Release writes the final value into the model (one setClipEffects()
// call) and closes the undo entry; a canceled grab reverts GES back to
// the pre-drag value and discards the undo entry.
Item {
    id: root

    property var timelinePanel: null
    property var timelineEngine: null
    property string clipId: ""
    property string effectId: ""
    property string paramName: ""
    property string label: paramName
    property real from: 0
    property real to: 1
    property real value: 0  // current committed value, bound by the caller

    implicitHeight: 40
    // Plain Item does NOT auto-bind height to implicitHeight the way
    // Control-derived types do - without this, height stays 0 (its
    // default), which anchors the Slider below to a zero-height parent:
    // it renders squashed to nothing and has no hit area to drag.
    height: implicitHeight

    // Set by the caller (EffectInspectorPanel) right before opening the
    // undo scope so a canceled drag has something exact to revert to.
    property real origValue: value
    property real liveValue: value
    // one arrow step: whole units on wide ranges (pixels), a hundredth of the range otherwise
    readonly property real step: (to - from) >= 100 ? 1 : (to - from) / 100
    readonly property int decimals: (to - from) >= 100 ? 0 : 2

    // A value set at once (typed / an arrow step): one undo step, written like a released drag.
    // `undoLabel` overrides the default "Adjust <label>" (the double-click reset says "Reset <label>")
    function commitValue(v, undoLabel) {
        v = Math.max(from, Math.min(to, v))
        if (Math.abs(v - value) < 1e-9) { valueField.text = root.liveValue.toFixed(root.decimals); return }
        root.liveValue = v
        if (!root.timelinePanel) return
        root.timelinePanel.beginUndoableGesture()
        var effects = root.timelinePanel.clipEffects(root.clipId)
        for (var i = 0; i < effects.length; i++)
            if (effects[i].id === root.effectId) { effects[i].params[root.paramName] = v; break }
        root.timelinePanel.setClipEffects(root.clipId, effects, true)
        root.timelinePanel.commitUndoableEdit(undoLabel || ("Adjust " + root.label))
    }
    // double-click on the slider = the param's default (a freshly added effect's value); the owner
    // supplies it (hasDefault false: nothing happens)
    property bool hasDefault: false
    property real defaultValue: 0
    onValueChanged: if (!slider.pressed) liveValue = value

    Row {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        spacing: 6

        Text {
            width: 90
            text: root.label
            color: "#cccccc"
            font.pixelSize: 11
            elide: Text.ElideRight
        }
        // the value: type a number (Enter / leaving the field applies it), the arrows step it
        TextField {
            id: valueField
            objectName: "paramValue_" + root.paramName
            width: 64; height: 18
            padding: 0; leftPadding: 4; rightPadding: 4
            font.pixelSize: 11
            color: "#dddddd"
            selectByMouse: true
            horizontalAlignment: Text.AlignRight
            validator: RegularExpressionValidator { regularExpression: /-?[0-9]*[.,]?[0-9]*/ }      // (a point or a comma, whatever the language of the computer)
            text: root.liveValue.toFixed(root.decimals)
            background: Rectangle { color: valueField.activeFocus ? "#2a2a2a" : "#333333"; border.color: valueField.activeFocus ? "#3daee9" : "#4a4a4a"; radius: 2 }
            onEditingFinished: {
                var v = parseFloat(text.replace(",", "."))
                if (isNaN(v)) { text = root.liveValue.toFixed(root.decimals); return }
                root.commitValue(v)
            }
            Keys.onUpPressed: root.commitValue(root.value + root.step)
            Keys.onDownPressed: root.commitValue(root.value - root.step)
            ToolTip.visible: hovered; ToolTip.delay: 600
            ToolTip.text: "Type a value and press Enter; Up / Down step it"
        }
        Repeater {
            model: [["-", -1, "Step down"], ["+", 1, "Step up"]]
            delegate: Rectangle {
                required property var modelData
                objectName: "paramStep_" + root.paramName + (modelData[1] < 0 ? "_down" : "_up")
                width: 18; height: 18; radius: 2
                color: sma.pressed ? "#4a4a4a" : (sma.containsMouse ? "#3d3d3d" : "#333333")
                border.color: "#4a4a4a"
                Text { anchors.centerIn: parent; text: modelData[0]; color: "#dddddd"; font.pixelSize: 12 }
                MouseArea {
                    id: sma
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: root.commitValue(root.value + modelData[1] * root.step)
                    // held: repeats
                    onPressAndHold: stepRepeat.start()
                    onReleased: stepRepeat.stop()
                    onCanceled: stepRepeat.stop()
                    Timer { id: stepRepeat; interval: 90; repeat: true; onTriggered: root.commitValue(root.value + modelData[1] * root.step) }
                }
                ToolTip.visible: sma.containsMouse; ToolTip.delay: 600
                ToolTip.text: modelData[2] + " by " + root.step.toFixed(root.decimals) + " (hold to repeat)"
            }
        }
    }

    Slider {
        id: slider
        objectName: "paramSlider_" + root.paramName
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        // Comfortably larger than the 14px handle so the drag grab area
        // isn't pixel-tight - purely ergonomic, not required for the
        // implicitHeight=0 fix below to work.
        height: 18
        from: root.from
        to: root.to
        value: root.value

        // Only follow external model changes while the user isn't
        // actively dragging - otherwise every live setClipEffectParam()
        // round-trip would fight the user's own drag.
        onValueChanged: {
            if (!pressed && !wheel.active) return
            root.liveValue = value
            if (root.timelineEngine)
                root.timelineEngine.setClipEffectParam(root.clipId, root.effectId, root.paramName, value)
            // setClipEffectParam() above already updated the GStreamer
            // element's property, but a PAUSED pipeline doesn't re-render
            // its currently-held frame just because a filter property
            // changed - the preview stays visually frozen on the
            // pre-change frame until something pushes a new buffer
            // through. holdRefreshTimer (re-armed on every move) fires
            // once the drag PAUSES while still held, forcing exactly one
            // redraw of the current frame - this is display-only, never
            // touches clipsModel/undo (those stay release-only, below).
            if (!holdRefreshTimer.running) holdRefreshTimer.start()
        }

        // See onValueChanged above. Deliberately debounced rather than
        // firing on every value change: a same-position seek is a real
        // (if cheap) GStreamer flush/reseek, and doing one per pixel of
        // mouse movement during a fast drag would be wasteful and could
        // visibly stutter the preview instead of smoothly following it.
        Timer {
            id: holdRefreshTimer
            // throttled: the picture follows WHILE dragging (one refresh per interval), not only when the mouse stops
            interval: 80
            repeat: false
            onTriggered: {
                if (!slider.pressed && !wheel.active) return
                if (!root.timelineEngine || root.timelineEngine.playing) return
                root.timelineEngine.seek(root.timelineEngine.position)
            }
        }

        // a gesture is a mouse press..release OR a burst of wheel notches (committed once, after the wheel stops)
        function gestureBegin() {
            root.origValue = root.value
            if (root.timelinePanel) root.timelinePanel.beginUndoableGesture()
        }
        function gestureEnd() {
            // onPressedChanged(false) fires on both a normal release
            // and after a canceled grab - QQuickSlider has no
            // separate onCanceled, so detect "did the value actually
            // move" to decide commit vs. abort instead.
            if (Math.abs(value - root.origValue) > 1e-6) {
                if (root.timelinePanel) {
                    var effects = root.timelinePanel.clipEffects(root.clipId)
                    for (var i = 0; i < effects.length; i++) {
                        if (effects[i].id === root.effectId) {
                            effects[i].params[root.paramName] = value
                            break
                        }
                    }
                    root.timelinePanel.setClipEffects(root.clipId, effects, true)
                    root.timelinePanel.commitUndoableEdit("Adjust " + root.label)
                }
            } else {
                if (root.timelineEngine)
                    root.timelineEngine.setClipEffectParam(root.clipId, root.effectId, root.paramName, root.origValue)
                if (root.timelinePanel) root.timelinePanel.abortUndoableEdit()
            }
        }
        onPressedChanged: pressed ? gestureBegin() : gestureEnd()

        WheelStep {
            id: wheel
            onWheelStarted: slider.gestureBegin()
            onWheelFinished: slider.gestureEnd()
        }
        TapHandler {
            enabled: root.hasDefault
            onDoubleTapped: Qt.callLater(function() { root.commitValue(root.defaultValue, "Reset " + root.label) })
        }

        // QQuickSlider derives its OWN implicitHeight from
        // implicitBackgroundHeight/implicitHandleHeight/implicitContentHeight
        // - never from these delegates' plain width/height. Without
        // implicitWidth/implicitHeight here, Slider.implicitHeight stays 0,
        // so the control's hit rect is empty (contains() false for every
        // point) even though the track/handle still PAINT correctly - Qt
        // Quick doesn't clip a child's rendering to its parent's bounds,
        // so a 0-height Slider with its handle positioned at
        // availableHeight/2-height/2 (negative, since availableHeight=0)
        // still looks right while being completely unclickable. Verified
        // live: slider.height was 0, handle y was -7, contains(handle
        // center) was false; after adding these two lines, height=14 and
        // contains() is true.
        background: Rectangle {
            implicitWidth: 200
            implicitHeight: 4
            x: slider.leftPadding
            y: slider.topPadding + slider.availableHeight / 2 - height / 2
            width: slider.availableWidth
            height: 4
            radius: 2
            color: "#3a3a3a"
            Rectangle {
                width: slider.visualPosition * parent.width
                height: parent.height
                color: "#3daee9"
                radius: 2
            }
        }
        handle: Rectangle {
            implicitWidth: 14
            implicitHeight: 14
            x: slider.leftPadding + slider.visualPosition * (slider.availableWidth - width)
            y: slider.topPadding + slider.availableHeight / 2 - height / 2
            width: 14
            height: 14
            radius: 7
            color: slider.pressed ? "#5fc4f8" : "#3daee9"
        }
    }
}
