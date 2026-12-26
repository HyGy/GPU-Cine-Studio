import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// RGB Mixer palette (Resolve): for each output channel how much of the input's red,
// green and blue it gets. The numbers are the corrector's mix-<out>-<in> params; in
// Monochrome only one slider of each group is used (mono-r / -g / -b).
Item {
    id: root
    property var ctl: null               // the NodeInspector
    readonly property bool mono: ctl ? (ctl.rev, ctl.val("mix-mono", 0) > 0.5) : false
    readonly property bool keepLum: ctl ? (ctl.rev, ctl.val("mix-lum", 1) > 0.5) : true
    // Auto Normalize of an output: the sum of its three sliders stays (a tool, not a part of the grade)
    property var normalize: ({})
    readonly property var chans: [{ key: "r", name: "Red", tint: "#e5322d" }, { key: "g", name: "Green", tint: "#27c93f" }, { key: "b", name: "Blue", tint: "#3d4be8" }]
    readonly property var monoDef: ({ r: 0.2126, g: 0.7152, b: 0.0722 })

    function pname(out, inp) { return mono ? "mono-" + inp : "mix-" + out + "-" + inp }
    function neutral(out, inp) { return mono ? monoDef[inp] : out === inp ? 1 : 0 }
    function value(out, inp) { return ctl ? (ctl.rev, ctl.val(pname(out, inp), neutral(out, inp))) : 0 }

    // the group's params with one slider at v (start: the group's values before the change)
    function changed(out, inp, v, start) {
        var p = {}
        p[pname(out, inp)] = v
        if (!mono && normalize[out]) {
            var d = (v - start[inp]) / 2
            chans.forEach(function(c) { if (c.key !== inp) p[pname(out, c.key)] = Math.max(-2, Math.min(2, start[c.key] - d)) })
        }
        return p
    }
    function group(out) { var s = {}; chans.forEach(function(c) { s[c.key] = value(out, c.key) }); return s }
    function commit(out, inp, v, label) { ctl.commitParams(changed(out, inp, v, group(out)), label) }
    function live(out, inp, v, start) { var p = changed(out, inp, v, start); for (var k in p) ctl.liveParam(k, p[k]) }
    // the picture's two channels change places, whatever the mixer makes of them
    function swap(a, b) {
        var p = {}
        chans.forEach(function(c) { p["mix-" + a + "-" + c.key] = value(b, c.key); p["mix-" + b + "-" + c.key] = value(a, c.key) })
        ctl.commitParams(p, "Swap channels")
    }

    component Tick: CheckBox {
        id: tick
        padding: 0
        spacing: 5
        implicitHeight: 20
        font.pixelSize: 11
        indicator: Rectangle {
            y: (tick.height - height) / 2; width: 13; height: 13; radius: 2
            color: tick.checked ? "#e07b39" : "#1b1c1f"; border.color: "#6d7177"
            Text { anchors.centerIn: parent; visible: tick.checked; text: "\u2713"; color: "white"; font.pixelSize: 10; font.bold: true }
        }
        contentItem: Text { leftPadding: 18; text: tick.text; font: tick.font; color: "#d0d3d8"; opacity: tick.enabled ? 1 : 0.4; verticalAlignment: Text.AlignVCenter }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 4
        spacing: 6

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.maximumHeight: 260
            spacing: 6
            Repeater {
                model: root.chans
                delegate: Rectangle {
                    id: out
                    required property var modelData
                    readonly property string okey: modelData.key
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    Layout.fillHeight: true
                    color: "#26282c"
                    radius: 3
                    Text {
                        id: title
                        x: 6; y: 5
                        text: out.width < 100 ? out.modelData.name : out.modelData.name + " Output"
                        color: "#d0d3d8"; font.pixelSize: 11
                    }
                    Rectangle {                          // Auto Normalize
                        objectName: "mixNormalize_" + out.okey
                        readonly property bool on: root.normalize[out.okey] === true
                        anchors { right: parent.right; rightMargin: 4; top: parent.top; topMargin: 4 }
                        width: 18; height: 16; radius: 2
                        visible: !root.mono
                        color: on ? "#e07b39" : normMa.containsMouse ? "#4a4d52" : "#1b1c1f"
                        Text { anchors.centerIn: parent; text: "N"; color: parent.on ? "white" : "#9aa0a6"; font.pixelSize: 10; font.bold: true }
                        MouseArea {
                            id: normMa
                            anchors.fill: parent; hoverEnabled: true
                            Accessible.role: Accessible.Button
                            Accessible.name: "Auto Normalize"
                            onClicked: { var n = Object.assign({}, root.normalize); n[out.okey] = !n[out.okey]; root.normalize = n }
                        }
                        ToolTip.visible: normMa.containsMouse; ToolTip.delay: 500
                        ToolTip.text: "Auto Normalize: the other two sliders make up for the one you move"
                    }
                    Row {
                        id: bars
                        anchors { left: parent.left; right: parent.right; top: title.bottom; bottom: parent.bottom; margins: 4; topMargin: 6 }
                        Repeater {
                            model: root.chans
                            delegate: Item {
                                id: cell
                                required property var modelData
                                readonly property string ikey: modelData.key
                                readonly property real v: root.value(out.okey, ikey)
                                width: bars.width / 3; height: bars.height
                                enabled: !root.mono || out.okey === ikey
                                opacity: enabled ? 1 : 0.25
                                Rectangle {
                                    id: bar
                                    objectName: "mixBar_" + out.okey + "_" + cell.ikey
                                    readonly property real travel: height / 2 - 6
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    width: Math.min(16, parent.width - 4); height: parent.height - 32; radius: width / 2
                                    color: "#17181a"
                                    Rectangle { y: parent.height / 2; width: parent.width; height: 1; color: "#4a4d53" }
                                    Rectangle {                      // from zero to the handle
                                        readonly property real h: Math.abs(cell.v) / 2 * bar.travel
                                        x: parent.width / 2 - 1.5; width: 3; height: h
                                        y: parent.height / 2 - (cell.v > 0 ? h : 0)
                                        color: cell.modelData.tint
                                    }
                                    Rectangle {
                                        anchors.horizontalCenter: parent.horizontalCenter
                                        y: parent.height / 2 - cell.v / 2 * bar.travel - 3
                                        width: 12; height: 6
                                        color: "#17181a"; border.color: cell.modelData.tint; border.width: 1.5
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        anchors.margins: -3
                                        preventStealing: true
                                        property real y0: 0
                                        property var start: ({})
                                        property bool begun: false
                                        onPressed: function(m) { y0 = m.y; start = root.group(out.okey); begun = false }
                                        onPositionChanged: function(m) {
                                            if (!pressed || (!begun && Math.abs(m.y - y0) < 2)) return
                                            if (!begun) { begun = true; root.ctl.gestureBegin() }
                                            root.live(out.okey, cell.ikey, Math.max(-2, Math.min(2, start[cell.ikey] + (y0 - m.y) / bar.travel * 2)), start)
                                        }
                                        function finish() { if (begun) { begun = false; root.ctl.gestureEnd("Adjust RGB Mixer") } }
                                        onReleased: finish()
                                        onCanceled: finish()
                                        onDoubleClicked: root.commit(out.okey, cell.ikey, root.neutral(out.okey, cell.ikey), "Reset RGB Mixer value")
                                    }
                                }
                                ValueField {
                                    objectName: "mix_" + out.okey + "_" + cell.ikey
                                    property var start: ({})
                                    anchors { bottom: parent.bottom; horizontalCenter: parent.horizontalCenter }
                                    boxWidth: Math.min(48, cell.width - 2)
                                    from: -2; to: 2
                                    value: cell.v
                                    defaultValue: root.neutral(out.okey, cell.ikey)
                                    underline: cell.modelData.tint
                                    onGestureStarted: { start = root.group(out.okey); root.ctl.gestureBegin() }
                                    onMoved: function(v) { root.live(out.okey, cell.ikey, v, start) }
                                    onGestureFinished: root.ctl.gestureEnd("Adjust RGB Mixer")
                                    onTyped: function(v) { root.commit(out.okey, cell.ikey, v, "Set RGB Mixer value") }
                                    onResetRequested: root.commit(out.okey, cell.ikey, defaultValue, "Reset RGB Mixer value")
                                }
                            }
                        }
                    }
                }
            }
        }
        Flow {
            Layout.fillWidth: true
            spacing: 12
            Tick {
                objectName: "mixMono"
                text: "Monochrome"
                checked: root.mono
                onClicked: { root.ctl.commitParams({ "mix-mono": checked ? 1 : 0 }, "Monochrome"); checked = Qt.binding(function() { return root.mono }) }
            }
            Tick {
                objectName: "mixLum"
                text: "Preserve Luminance"
                enabled: !root.mono
                checked: root.keepLum
                onClicked: { root.ctl.commitParams({ "mix-lum": checked ? 1 : 0 }, "Preserve Luminance"); checked = Qt.binding(function() { return root.keepLum }) }
            }
            Row {
                spacing: 4
                enabled: !root.mono
                opacity: enabled ? 1 : 0.4
                Repeater {
                    model: [[0, 1], [1, 2], [0, 2]]
                    delegate: Rectangle {
                        id: sw
                        required property var modelData
                        readonly property var a: root.chans[modelData[0]]
                        readonly property var b: root.chans[modelData[1]]
                        objectName: "mixSwap_" + a.key + b.key
                        width: 38; height: 20; radius: 3
                        color: swMa.containsMouse ? "#4a4d52" : "#3a3d42"
                        Rectangle { x: 5; anchors.verticalCenter: parent.verticalCenter; width: 8; height: 8; radius: 4; color: sw.a.tint }
                        Text { anchors.centerIn: parent; text: "\u21c4"; color: "#d0d3d8"; font.pixelSize: 11 }
                        Rectangle { x: 25; anchors.verticalCenter: parent.verticalCenter; width: 8; height: 8; radius: 4; color: sw.b.tint }
                        MouseArea {
                            id: swMa
                            anchors.fill: parent; hoverEnabled: true
                            Accessible.role: Accessible.Button
                            Accessible.name: "Swap " + sw.a.name + " and " + sw.b.name
                            onClicked: root.swap(sw.a.key, sw.b.key)
                        }
                        ToolTip.visible: swMa.containsMouse; ToolTip.delay: 500; ToolTip.text: "Swap " + sw.a.name + " and " + sw.b.name
                    }
                }
            }
        }
        Item { Layout.fillHeight: true; Layout.preferredHeight: 0 }
    }
}
