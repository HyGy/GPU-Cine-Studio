import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "ColourMath.js" as CM

// Lift / Gamma / Gain / Offset: title + reset icon, wheel, Y/R/G/B numbers, jog strip (master).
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
    // the number row: Y (the master) R G B, like Resolve
    readonly property var fieldKeys: ["master", "r", "g", "b"]
    readonly property var fieldLabels: ["Y", "R", "G", "B"]
    readonly property var chanColors: ["#cfd3d8", "#e55353", "#4caf50", "#4a9eff"]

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

    RowLayout {
        Layout.fillWidth: true
        Item { Layout.fillWidth: true }
        Text { text: root.title; color: "#dddddd"; font.pixelSize: 12; font.bold: true }
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 16
            Text {
                objectName: root.kind + "Reset"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                text: "\u21BA"
                color: resetMouse.containsMouse ? "#ffffff" : "#8a8f96"
                font.pixelSize: 14
                MouseArea {
                    id: resetMouse
                    anchors.fill: parent
                    anchors.margins: -4
                    hoverEnabled: true
                    onClicked: {
                        var p = {}
                        for (var i = 0; i < 3; i++) p[root.kind + "-" + root.chanNames[i]] = root.neutral
                        p[root.kind + "-master"] = root.neutral
                        root.ctl.commitParams(p, "Reset " + root.title)
                    }
                }
            }
        }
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

    RowLayout {
        Layout.alignment: Qt.AlignHCenter
        spacing: 4
        Repeater {
            model: 4
            delegate: Row {
                id: ch
                required property int index
                spacing: 2
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.fieldLabels[ch.index]
                    color: root.chanColors[ch.index]
                    font.pixelSize: 10
                    font.bold: true
                }
                Rectangle {
                    width: 34; height: 18
                    color: "#1b1d20"
                    border.color: field.activeFocus ? "#3daee9" : "#3a3a3a"
                    TextInput {
                        id: field
                        objectName: root.kind + "_" + root.fieldKeys[ch.index]
                        anchors.fill: parent
                        anchors.margins: 2
                        horizontalAlignment: Text.AlignRight
                        verticalAlignment: Text.AlignVCenter
                        color: "#dddddd"
                        font.pixelSize: 10
                        selectByMouse: true
                        validator: RegularExpressionValidator { regularExpression: /^-?[0-9]{0,4}[.,]?[0-9]{0,4}$/ }
                        readonly property real stored: root.ctl ? (root.ctl.rev, root.ctl.val(root.kind + "-" + root.fieldKeys[ch.index], root.neutral)) : root.neutral
                        text: stored.toFixed(3)
                        onEditingFinished: {
                            var v = parseFloat(text.replace(",", "."))
                            if (!isNaN(v) && Math.abs(v - stored) > 1e-9) {
                                var p = {}
                                p[root.kind + "-" + root.fieldKeys[ch.index]] = v
                                root.ctl.commitParams(p, "Set " + root.title + " " + root.fieldLabels[ch.index])
                            }
                            text = Qt.binding(function() { return stored.toFixed(3) })
                            focus = false
                        }
                    }
                }
            }
        }
    }

    // jog strip: drag left / right to change the master value
    Rectangle {
        id: jog
        objectName: root.kind + "Jog"
        Layout.fillWidth: true
        Layout.preferredHeight: 14
        radius: 7
        color: "#17191c"
        border.color: "#2e3136"
        property real startVal: 0
        Row {
            anchors.centerIn: parent
            spacing: 3
            Repeater { model: 28; delegate: Rectangle { width: 2; height: 6; color: "#585d64" } }
        }
        MouseArea {
            anchors.fill: parent
            property real x0: 0
            onPressed: function(m) {
                x0 = m.x
                jog.startVal = root.ctl.val(root.kind + "-master", root.neutral)
                root.ctl.gestureBegin()
            }
            onPositionChanged: function(m) {
                if (!pressed) return
                var v = jog.startVal + (m.x - x0) / 300 * (root.masterTo - root.masterFrom)
                root.ctl.liveParam(root.kind + "-master", Math.max(root.masterFrom, Math.min(root.masterTo, v)))
            }
            onReleased: root.ctl.gestureEnd("Adjust " + root.title + " master")
            onDoubleClicked: root.ctl.commitParams({ [root.kind + "-master"]: root.neutral }, "Reset " + root.title + " master")
        }
    }
}
