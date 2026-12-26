import QtQuick
import QtQuick.Controls

// Resolve's Primaries - Color Bars: the numbers of a wheel as upright sliders (Y R G B,
// Offset R G B with steps up / down), in the wheel's place. Same params as the wheels.
Item {
    id: root
    property string kind: "lift"
    property string title: "Lift"
    property var group: null             // the ColourWheelGroup: shown(key), own(value)
    property var ctl: null
    property var fields: []                // [{key, label, color}] of the number row
    property real neutral: 0
    property real half: 0.5                // from the middle to an end
    implicitHeight: 96

    Rectangle { anchors.centerIn: parent; width: Math.min(parent.width - 8, 140); height: 1; color: "#4a4d53" }
    Row {
        anchors.centerIn: parent
        spacing: 13
        Repeater {
            model: root.fields
            delegate: Rectangle {
                id: bar
                required property var modelData
                readonly property string pname: root.kind + "-" + modelData.key
                readonly property real value: root.ctl ? (root.ctl.rev, root.group.shown(modelData.key)) : root.neutral
                readonly property real norm: Math.max(-1, Math.min(1, (value - root.neutral) / root.half))
                readonly property real travel: height / 2 - 6
                readonly property bool steps: root.kind === "offset"
                readonly property color tint: modelData.key === "y" ? "#e4e6e8" : modelData.key === "r" ? "#e5322d" : modelData.key === "g" ? "#27c93f" : "#3d4be8"
                objectName: root.kind + "Bar_" + modelData.key
                width: 16; height: 86; radius: 8
                color: "#17181a"
                // Gain is a level: lit up to the handle
                Item {
                    visible: root.kind === "gain"
                    clip: true
                    x: 1; width: parent.width - 2
                    y: knob.y + 3; height: parent.height - y - 1
                    Rectangle {
                        anchors.bottom: parent.bottom
                        width: parent.width; height: bar.height - 2; radius: 7
                        gradient: Gradient {
                            GradientStop { position: Math.min(0.9, Math.max(0, (knob.y + 3) / bar.height)); color: bar.tint }
                            GradientStop { position: 1; color: "#101113" }
                        }
                    }
                }
                Repeater {
                    model: bar.steps ? [1, -1] : []
                    delegate: Text {
                        required property int modelData
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: modelData > 0 ? 1 : bar.height - height - 1
                        text: "\u2039"; rotation: modelData > 0 ? 90 : -90
                        color: "#8a8f96"; font.pixelSize: 14
                    }
                }
                Rectangle {
                    id: knob
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: bar.height / 2 - bar.norm * bar.travel - height / 2
                    width: 12; height: 6
                    color: "#17181a"; border.color: bar.tint; border.width: 1.5
                    Rectangle { anchors.centerIn: parent; width: 6; height: 1; color: "#d8dade" }
                }
                MouseArea {
                    anchors.fill: parent
                    anchors.margins: -3
                    preventStealing: true
                    property real y0: 0
                    property real v0: 0
                    property bool begun: false
                    onPressed: function(m) { y0 = m.y; v0 = bar.value; begun = false }
                    onPositionChanged: function(m) {
                        if (!pressed) return
                        if (!begun && Math.abs(m.y - y0) < 2) return
                        if (!begun) { begun = true; root.ctl.gestureBegin() }
                        var v = v0 + (y0 - m.y) / bar.travel * root.half
                        root.ctl.liveParam(bar.pname, root.group.own(Math.max(Math.min(v0, root.neutral - root.half), Math.min(Math.max(v0, root.neutral + root.half), v))))
                    }
                    function finish() { if (begun) { begun = false; root.ctl.gestureEnd("Adjust " + root.title + " " + bar.modelData.label) } }
                    onReleased: finish()
                    onCanceled: finish()
                    onClicked: function(m) {
                        // the arrows at the ends: one point (1.00 in the number under it)
                        var d = !bar.steps ? 0 : m.y < 20 ? 1 : m.y > height - 20 ? -1 : 0
                        if (d === 0 || Math.abs(m.y - y0) >= 2) return
                        var p = {}
                        p[bar.pname] = root.group.own(bar.value + d * 0.02)
                        root.ctl.commitParams(p, "Adjust " + root.title + " " + bar.modelData.label)
                    }
                    onDoubleClicked: function(m) {
                        if (bar.steps && (m.y < 20 || m.y > height - 20)) return
                        var p = {}
                        p[bar.pname] = root.neutral
                        root.ctl.commitParams(p, "Reset " + root.title + " " + bar.modelData.label)
                    }
                }
            }
        }
    }
}
