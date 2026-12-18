import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "ColourMath.js" as CM

// Lift / Gamma / Gain / Offset: wheel + master slider + R/G/B numbers.
// Reads values through ctl.val(), writes through ctl (NodeInspector).
ColumnLayout {
    id: root

    property string kind: "lift"          // lift | gamma | gain | offset
    property string title: "Lift"
    property var ctl: null
    property real masterFrom: -0.5
    property real masterTo: 0.5
    property alias wheel: wheel

    spacing: 3

    readonly property real neutral: CM.neutral(kind)
    readonly property var chanNames: ["r", "g", "b"]
    readonly property var chanColors: ["#e55353", "#4caf50", "#4a9eff"]

    // dot position from the stored (or live) r/g/b
    readonly property var uv: {
        ctl && ctl.rev
        return CM.rgbToWheel(kind, ctl ? ctl.val(kind + "-r", neutral) : neutral,
                             ctl ? ctl.val(kind + "-g", neutral) : neutral,
                             ctl ? ctl.val(kind + "-b", neutral) : neutral)
    }

    function setRgb(u, v) {
        var rgb = CM.wheelToRgb(kind, u, v)
        for (var i = 0; i < 3; i++) ctl.liveParam(kind + "-" + chanNames[i], rgb[i])
    }

    Text {
        Layout.alignment: Qt.AlignHCenter
        text: root.title
        color: "#dddddd"
        font.pixelSize: 12
        font.bold: true
    }

    ColourWheel {
        id: wheel
        objectName: root.kind + "Wheel"
        Layout.alignment: Qt.AlignHCenter
        u: root.uv.u
        v: root.uv.v
        onGestureStarted: root.ctl.gestureBegin()
        onMoved: function(u, v) { root.setRgb(u, v) }
        onGestureFinished: root.ctl.gestureEnd("Adjust " + root.title)
        onResetRequested: {
            var p = {}
            for (var i = 0; i < 3; i++) p[root.kind + "-" + root.chanNames[i]] = root.neutral
            root.ctl.commitParams(p, "Reset " + root.title)
        }
    }

    ColourSlider {
        objectName: root.kind + "Master"
        Layout.fillWidth: true
        label: "Master"
        from: root.masterFrom
        to: root.masterTo
        defaultValue: root.neutral
        value: root.ctl ? (root.ctl.rev, root.ctl.val(root.kind + "-master", root.neutral)) : root.neutral
        onGestureStarted: root.ctl.gestureBegin()
        onMoved: function(v) { root.ctl.liveParam(root.kind + "-master", v) }
        onGestureFinished: root.ctl.gestureEnd("Adjust " + root.title + " master")
        onTyped: function(v) { root.ctl.commitParams({ [root.kind + "-master"]: v }, "Set " + root.title + " master") }
        onResetRequested: root.ctl.commitParams({ [root.kind + "-master"]: root.neutral }, "Reset " + root.title + " master")
    }

    RowLayout {
        Layout.alignment: Qt.AlignHCenter
        spacing: 4
        Repeater {
            model: 3
            delegate: Row {
                id: ch
                required property int index
                spacing: 2
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.chanNames[ch.index].toUpperCase()
                    color: root.chanColors[ch.index]
                    font.pixelSize: 10
                    font.bold: true
                }
                Rectangle {
                    width: 38; height: 18
                    color: "#1b1d20"
                    border.color: field.activeFocus ? "#3daee9" : "#3a3a3a"
                    TextInput {
                        id: field
                        objectName: root.kind + "_" + root.chanNames[ch.index]
                        anchors.fill: parent
                        anchors.margins: 2
                        horizontalAlignment: Text.AlignRight
                        verticalAlignment: Text.AlignVCenter
                        color: "#dddddd"
                        font.pixelSize: 10
                        selectByMouse: true
                        validator: RegularExpressionValidator { regularExpression: /^-?[0-9]{0,4}[.,]?[0-9]{0,4}$/ }
                        readonly property real stored: root.ctl ? (root.ctl.rev, root.ctl.val(root.kind + "-" + root.chanNames[ch.index], root.neutral)) : root.neutral
                        text: stored.toFixed(3)
                        onEditingFinished: {
                            var v = parseFloat(text.replace(",", "."))
                            if (!isNaN(v) && Math.abs(v - stored) > 1e-9) {
                                var p = {}
                                p[root.kind + "-" + root.chanNames[ch.index]] = v
                                root.ctl.commitParams(p, "Set " + root.title + " " + root.chanNames[ch.index].toUpperCase())
                            }
                            text = Qt.binding(function() { return stored.toFixed(3) })
                            focus = false
                        }
                    }
                }
            }
        }
    }
}
