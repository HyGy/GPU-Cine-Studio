import QtQuick
import QtQuick.Controls
import "../components"

// Compact slider with an editable number, for the Colour tab inspector.
// Dumb on purpose: `value` comes in (the owner folds a running drag into it),
// the gesture goes out through signals - the owner does the live engine
// updates and the single undo step (NodeInspector.gestureBegin/liveParam/
// gestureEnd). Double-click resets.
Item {
    id: root

    property string label: ""
    property real from: 0
    property real to: 1
    property real value: 0
    property real defaultValue: 0
    property int decimals: 2
    property color accent: "#3daee9"
    property bool compact: false

    signal gestureStarted()
    signal moved(real value)          // live, while dragging
    signal gestureFinished()
    signal typed(real value)          // number field edited
    signal resetRequested()

    implicitHeight: 38
    height: implicitHeight

    function clamp(v) { return Math.max(root.from, Math.min(root.to, v)) }

    Row {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        spacing: 4
        Text {
            width: parent.width - numberBox.width - 4
            text: root.label
            color: "#cccccc"
            font.pixelSize: 11
            elide: Text.ElideRight
        }
        TextInput {
            id: numberBox
            width: 44
            horizontalAlignment: Text.AlignRight
            color: activeFocus ? "white" : "#aaaaaa"
            font.pixelSize: 11
            selectByMouse: true
            validator: RegularExpressionValidator { regularExpression: /^-?[0-9]{0,4}[.,]?[0-9]{0,4}$/ }
            text: root.value.toFixed(root.decimals)
            onEditingFinished: {
                var v = parseFloat(text.replace(",", "."))
                if (!isNaN(v) && Math.abs(v - root.value) > 1e-9) root.typed(root.clamp(v))
                text = Qt.binding(function() { return root.value.toFixed(root.decimals) })
                focus = false
            }
        }
    }

    Slider {
        id: slider
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 18
        from: root.from
        to: root.to
        value: root.value
        onMoved: root.moved(value)
        onPressedChanged: pressed ? root.gestureStarted() : root.gestureFinished()

        // wheel: a burst = one gesture, through the same signals as a drag (the slider moves itself and emits moved())
        WheelStep {
            onWheelStarted: root.gestureStarted()
            onWheelFinished: root.gestureFinished()
        }

        TapHandler {
            onDoubleTapped: Qt.callLater(root.resetRequested)   // after the 2nd release ended its gesture
        }

        background: Rectangle {
            implicitWidth: 100
            implicitHeight: 4
            x: slider.leftPadding
            y: slider.topPadding + slider.availableHeight / 2 - height / 2
            width: slider.availableWidth
            height: 4
            radius: 2
            color: "#3a3a3a"
            Rectangle {
                // Fill from the neutral value, not from the left edge.
                readonly property real nx: (Math.max(root.from, Math.min(root.to, root.defaultValue)) - root.from) / Math.max(1e-9, root.to - root.from)
                x: Math.min(nx, slider.visualPosition) * parent.width
                width: Math.abs(slider.visualPosition - nx) * parent.width
                height: parent.height
                color: root.accent
                radius: 2
            }
        }
        handle: Rectangle {
            implicitWidth: 12
            implicitHeight: 12
            x: slider.leftPadding + slider.visualPosition * (slider.availableWidth - width)
            y: slider.topPadding + slider.availableHeight / 2 - height / 2
            width: 12
            height: 12
            radius: 6
            color: slider.pressed ? "#5fc4f8" : root.accent
        }
    }
}
