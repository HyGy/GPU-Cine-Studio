import QtQuick
import QtQuick.Controls
import "../components"
import QtQuick.Layouts
import "ColourMath.js" as CM

// Lift / Gamma / Gain / Offset, on the Log page Shadow / Midtone / Highlights / Offset: title + reset icon, wheel (or bars), Y/R/G/B numbers, jog strip (master).
// Reads values through ctl.val(), writes through ctl (NodeInspector).
ColumnLayout {
    id: root

    property string kind: "lift"          // lift | gamma | gain | offset | log-shadow | log-midtone | log-highlight
    property string title: "Lift"
    property var ctl: null
    property real masterFrom: -0.5
    property real masterTo: 0.5
    property alias wheel: wheel
    property bool bars: false

    spacing: 5

    readonly property real neutral: CM.neutral(kind)
    readonly property var chanNames: ["r", "g", "b"]
    // the number row like Resolve: Y (the luma only: lift-y, gamma-y, gain-y) R G B, each with the master
    // in it, which is the jog wheel. Offset and the Log wheels show R G B only; display: Offset 25.00 = 0
    readonly property bool rgbOnly: kind === "offset" || kind.indexOf("log-") === 0
    readonly property var fields: (rgbOnly ? [] : [{ key: "y", label: "Y", color: "#e4e6e8" }]).concat([
        { key: "r", label: "R", color: "#e5484d" }, { key: "g", label: "G", color: "#46a758" }, { key: "b", label: "B", color: "#3e63dd" }])
    readonly property real master: ctl ? (ctl.rev, ctl.val(kind + "-master", neutral)) : neutral
    function shown(key) { return CM.shown(kind, ctl ? ctl.val(kind + "-" + key, neutral) : neutral, master) }
    function own(value) { return CM.own(kind, value, master) }
    readonly property real dScale: kind === "offset" ? 50 : 1
    readonly property real dShift: kind === "offset" ? 25 : 0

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

    // the point picker of this wheel (Resolve: black point at Lift, white point at Gain)
    readonly property string pointKind: kind === "lift" ? "black" : kind === "gain" ? "white" : ""

    RowLayout {
        Layout.fillWidth: true
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 20
            Rectangle {
                objectName: root.kind + "PointPicker"
                visible: root.pointKind !== ""
                readonly property bool on: !!root.ctl && root.pointKind !== "" && root.ctl.pointTool === root.pointKind
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: 22; height: 20; radius: 3
                color: on ? "#3a6ea5" : (pointMouse.containsMouse ? "#2d3035" : "transparent")
                ToolGlyph {
                    anchors.centerIn: parent
                    width: 16; height: 16
                    kind: root.pointKind === "black" ? "pointBlack" : "pointWhite"
                    tint: parent.on || pointMouse.containsMouse ? "#ffffff" : "#d8dade"
                }
                MouseArea {
                    id: pointMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: root.ctl.pointTool = parent.on ? "" : root.pointKind
                }
                ToolTip.visible: pointMouse.containsMouse; ToolTip.delay: 500
                ToolTip.text: root.pointKind === "black" ? "Pick black point: click what should be black in the picture (Esc: cancel)"
                                                         : "Pick white point: click what should be white in the picture (Esc: cancel)"
            }
        }
        Text { text: root.title; color: "#e8eaed"; font.pixelSize: 12 }
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 20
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
                        if (!root.rgbOnly) p[root.kind + "-y"] = root.neutral
                        root.ctl.commitParams(p, "Reset " + root.title)
                    }
                }
            }
        }
    }

    ColourWheel {
        id: wheel
        objectName: root.kind + "Wheel"
        visible: !root.bars
        Layout.alignment: Qt.AlignHCenter
        u: root.uv.u
        v: root.uv.v
        // Resolve: 0 ends at the bottom, Gain's 1.00 half a turn further, at the top
        masterTurn: !root.ctl ? 0 : (root.ctl.rev, root.ctl.val(root.kind + "-master", root.neutral)) / (root.kind === "gain" ? 1 : 2 * root.masterTo)
        onGestureStarted: root.ctl.gestureBegin()
        onMoved: function(u, v) { root.setRgb(u, v) }
        onGestureFinished: root.ctl.gestureEnd("Adjust " + root.title)
        onResetRequested: {
            var p = {}
            for (var i = 0; i < 3; i++) p[root.kind + "-" + root.chanNames[i]] = root.neutral
            root.ctl.commitParams(p, "Reset " + root.title)
        }
    }

    ColourBars {
        objectName: root.kind + "Bars"
        visible: root.bars
        Layout.fillWidth: true
        Layout.preferredHeight: wheel.implicitHeight
        group: root
        ctl: root.ctl; kind: root.kind; title: root.title
        fields: root.fields; neutral: root.neutral
        half: (root.masterTo - root.masterFrom) / 2
    }

    RowLayout {
        Layout.alignment: Qt.AlignHCenter
        spacing: 3
        Repeater {
            model: root.fields
            delegate: ValueField {
                id: ch
                required property var modelData
                objectName: root.kind + "_" + modelData.key
                readonly property string pname: root.kind + "-" + modelData.key
                boxWidth: root.rgbOnly ? 46 : 36
                from: CM.shown(root.kind, modelData.key === "y" ? root.masterFrom : root.neutral - 1, root.master)
                to: CM.shown(root.kind, modelData.key === "y" ? root.masterTo : root.neutral + 1, root.master)
                defaultValue: root.master
                scale: root.dScale; shift: root.dShift
                scrubRange: 200
                underline: modelData.color
                value: root.ctl ? (root.ctl.rev, root.shown(modelData.key)) : root.neutral
                onGestureStarted: root.ctl.gestureBegin()
                onMoved: function(v) { root.ctl.liveParam(pname, root.own(v)) }
                onGestureFinished: root.ctl.gestureEnd("Adjust " + root.title + " " + ch.modelData.label)
                onTyped: function(v) { var p = {}; p[pname] = root.own(v); root.ctl.commitParams(p, "Set " + root.title + " " + ch.modelData.label) }
                onResetRequested: { var p = {}; p[pname] = root.neutral; root.ctl.commitParams(p, "Reset " + root.title + " " + ch.modelData.label) }
            }
        }
    }

    // jog strip: drag left / right to change the master value
    Rectangle {
        id: jog
        objectName: root.kind + "Jog"
        Layout.alignment: Qt.AlignHCenter
        Layout.preferredWidth: 150
        Layout.preferredHeight: 14
        radius: 7
        color: "#0f1012"
        border.color: "#2e3136"
        property real startVal: 0
        Row {                                  // bright in the middle, dark at the ends
            anchors.centerIn: parent
            spacing: 2
            Repeater {
                model: 31
                delegate: Rectangle { required property int index; width: 2; height: 6; color: "#b9bdc3"; opacity: 0.12 + 0.75 * Math.pow(1 - Math.abs(index - 15) / 16, 1.4) }
            }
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
        // wheel over the master jog: a hundredth of the range per notch; a burst = one gesture
        WheelStep {
            slider: null
            onWheelStarted: { jog.startVal = root.ctl.val(root.kind + "-master", root.neutral); root.ctl.gestureBegin() }
            onStepped: function(n) {
                var v = root.ctl.val(root.kind + "-master", root.neutral) + n * (root.masterTo - root.masterFrom) / 100
                root.ctl.liveParam(root.kind + "-master", Math.max(root.masterFrom, Math.min(root.masterTo, v)))
            }
            onWheelFinished: root.ctl.gestureEnd("Adjust " + root.title + " master")
        }
    }
}
