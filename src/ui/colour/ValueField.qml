import QtQuick
import QtQuick.Controls
import "../components"

// Resolve-style numeric field: a dark box with the number and a coloured
// underline. Click = type a value; press and drag sideways = scrub (live, one
// gesture); double-click = reset. `value` is the STORED value; what the box shows
// is value * scale + shift (Resolve's display scales, e.g. Saturation 1.0 shown as
// 50.00). Gesture handling goes out through signals, like ColourSlider.
Item {
    id: root

    property string label: ""           // text left of the box (empty: none)
    property real from: 0               // stored range the scrub speed is based on
    property real to: 1
    property real min: from             // hard limits (typed and scrubbed values): may be wider
    property real max: to               // than from..to, e.g. the engine's full range
    property real value: 0
    property real defaultValue: 0
    property int decimals: 2
    property real scale: 1
    property real shift: 0
    property real scrubRange: 120       // pixels for the whole range
    property color underline: "#cfd3d8"
    // Resolve-like patterned underline: colours spread evenly left to right (empty = plain `underline`)
    property var underlineStops: []
    property string tip: ""             // tooltip
    property alias field: input
    property int boxWidth: 62

    signal gestureStarted()
    signal moved(real value)
    signal gestureFinished()
    signal typed(real value)
    signal resetRequested()

    implicitWidth: (labelText.visible ? labelText.implicitWidth + 6 : 0) + boxWidth
    implicitHeight: 28
    // the engine has nothing behind it yet: greyed out, cannot be changed, the tooltip says so
    property bool notYet: false
    opacity: notYet ? 0.25 : enabled ? 1.0 : 0.45
    MouseArea {
        id: closed
        z: 10
        anchors.fill: parent
        visible: root.notYet
        hoverEnabled: true
        onWheel: function(w) { w.accepted = true }
        ToolTip.visible: containsMouse
        ToolTip.delay: 300
        ToolTip.text: root.label + ": not available yet"
    }

    function clamp(v) { return Math.max(root.min, Math.min(root.max, v)) }
    function shown(v) { return (v * root.scale + root.shift).toFixed(root.decimals) }

    Text {
        id: labelText
        visible: root.label !== ""
        anchors.verticalCenter: box.verticalCenter
        text: root.label
        color: "#9aa0a6"
        font.pixelSize: 12
    }
    Rectangle {
        id: box
        x: root.width - root.boxWidth
        width: root.boxWidth
        height: 20
        radius: 2
        color: "#141618"
        border.width: 1
        border.color: input.activeFocus ? "#3daee9" : "#2f3237"
        TextInput {
            id: input
            anchors.fill: parent
            anchors.leftMargin: 3; anchors.rightMargin: 3
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: "#e4e6e8"
            font.pixelSize: 12
            selectByMouse: false
            readOnly: !activeFocus
            validator: RegularExpressionValidator { regularExpression: /^-?[0-9]{0,5}[.,]?[0-9]{0,4}$/ }
            text: root.shown(root.value)
            onEditingFinished: {
                var v = (parseFloat(text.replace(",", ".")) - root.shift) / root.scale
                if (!isNaN(v) && Math.abs(v - root.value) > 1e-9) root.typed(root.clamp(v))
                text = Qt.binding(function() { return root.shown(root.value) })
                focus = false
            }
        }
        MouseArea {
            anchors.fill: parent
            enabled: root.enabled
            hoverEnabled: true
            preventStealing: true
            cursorShape: input.activeFocus ? Qt.IBeamCursor : Qt.SizeHorCursor
            property real x0: 0
            property real v0: 0
            property bool begun: false
            onPressed: function(m) { x0 = m.x; v0 = root.value; begun = false }
            onPositionChanged: function(m) {
                if (!pressed || input.activeFocus) return
                if (!begun && Math.abs(m.x - x0) > 3) { begun = true; root.gestureStarted() }
                if (begun) root.moved(root.clamp(v0 + (m.x - x0) / root.scrubRange * (root.to - root.from)))
            }
            onReleased: {
                if (begun) { begun = false; root.gestureFinished() }
                else if (!input.activeFocus) { input.forceActiveFocus(); input.selectAll() }
            }
            onCanceled: if (begun) { begun = false; root.gestureFinished() }
            onDoubleClicked: { begun = false; input.focus = false; root.resetRequested() }
            ToolTip.visible: containsMouse && !pressed && root.tip !== "" && !input.activeFocus
            ToolTip.delay: 500
            ToolTip.text: root.tip
        }
    }
    // wheel over the field: a hundredth of the range per notch (Shift: a tenth of that); a burst = one gesture
    WheelStep {
        slider: null
        enabled: root.enabled
        onWheelStarted: root.gestureStarted()
        onStepped: function(n) { root.moved(root.clamp(root.value + n * (root.to - root.from) / 100)) }
        onWheelFinished: root.gestureFinished()
    }
    Rectangle {
        x: box.x + 6; y: box.y + box.height + 3
        width: box.width - 12; height: 3; radius: 1.5
        color: root.underline
        objectName: "valueUnderline"
        clip: true
        // segments between consecutive colours, each a two-stop horizontal gradient
        Row {
            anchors.fill: parent
            visible: root.underlineStops.length > 1
            Repeater {
                model: Math.max(0, root.underlineStops.length - 1)
                delegate: Rectangle {
                    required property int index
                    width: parent.width / Math.max(1, root.underlineStops.length - 1)
                    height: parent.height
                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0; color: root.underlineStops[index] }
                        GradientStop { position: 1; color: root.underlineStops[index + 1] }
                    }
                }
            }
        }
    }
    // tooltip of a disabled ("coming") field: the wrapper still sees the mouse
    MouseArea {
        anchors.fill: parent
        enabled: root.tip !== "" && !root.enabled
        hoverEnabled: true
        acceptedButtons: Qt.NoButton
        ToolTip.visible: containsMouse
        ToolTip.delay: 400
        ToolTip.text: root.tip
    }
}
