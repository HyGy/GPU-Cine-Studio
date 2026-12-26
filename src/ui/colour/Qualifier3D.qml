import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The 3D mode of the Qualifier palette (Resolve): the picked colours with their
// lines (Strokes list), the four ways of keying, the colours in the UV plane and
// on the brightness bar with what is selected around them, and the values.
// The maths: src/core/gl/gstgradeq3.h.
ColumnLayout {
    id: root
    property var d: null                 // qualifier.d3 (ColourStaticStore)
    property var defaults: ({})
    signal edited(string name, var value)
    signal stroke(int index, var patch)  // patch null = removed
    spacing: 6

    readonly property var strokes: d ? d.strokes : []
    readonly property real tight: d && d.kind === "tight" ? 0.25 : 1
    // a colour (0..1) -> [y, u, v] as the engine places it (moved and turned)
    function yuv(c) {
        var y = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2], u = (c[2] - y) / 1.8556, v = (c[0] - y) / 1.5748
        var a = d.angle * Math.PI / 180
        return [y, u * Math.cos(a) - v * Math.sin(a) + d.x / 400, u * Math.sin(a) + v * Math.cos(a) + d.y / 400]
    }
    function mean(s) {
        var m = [0, 0, 0]
        s.colors.forEach(function(c) { for (var i = 0; i < 3; i++) m[i] += c[i] / s.colors.length })
        return m
    }

    component Value: ValueField {
        property string name: ""
        objectName: "q3_" + name
        boxWidth: 44
        from: 0; to: 100; decimals: 1
        value: root.d ? root.d[name] : 0
        defaultValue: root.defaults[name] || 0
        onMoved: function(x) { root.edited(name, x) }
        onTyped: function(x) { root.edited(name, x) }
        onResetRequested: root.edited(name, defaultValue)
    }

    Row {
        spacing: 0
        Repeater {
            model: [["soft", "Soft", "The key fades smoothly from the picked colours on"],
                    ["flat", "Flat", "Everything within the tolerance is selected fully"],
                    ["tight", "Tight", "Only the very colours picked, without any softness"],
                    ["luma", "Luma", "Only the brightness of the picked colours counts"]]
            delegate: Rectangle {
                id: kindBox
                required property var modelData
                objectName: "q3Kind_" + modelData[0]
                readonly property bool on: !!root.d && root.d.kind === modelData[0]
                width: 54; height: 22
                color: on ? "#16181b" : "#2d3035"; border.color: "#46494e"
                Text { anchors.centerIn: parent; text: kindBox.modelData[1]; color: kindBox.on ? "#ffffff" : "#aeb3b9"; font.pixelSize: 12 }
                MouseArea { id: kma; anchors.fill: parent; hoverEnabled: true; onClicked: root.edited("kind", kindBox.modelData[0]) }
                ToolTip.visible: kma.containsMouse; ToolTip.delay: 500; ToolTip.text: modelData[2]
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 8

        // ---- the picked colours ----
        Rectangle {
            Layout.preferredWidth: 168
            Layout.preferredHeight: 124
            Layout.alignment: Qt.AlignTop
            color: "#1a1c1f"; border.color: "#35383d"
            Text {
                anchors.centerIn: parent
                width: parent.width - 16
                visible: !root.strokes.length
                horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                text: "Draw a line on the monitor over the colours to select"
                color: "#8d9299"; font.pixelSize: 11
            }
            ListView {
                id: list
                objectName: "q3Strokes"
                anchors.fill: parent; anchors.margins: 1
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: root.strokes.length
                ScrollBar.vertical: ScrollBar {}
                delegate: Item {
                    id: rowItem
                    required property int index
                    readonly property var s: root.strokes[index] || { colors: [[0, 0, 0]] }
                    readonly property var m: root.mean(s)
                    readonly property bool on: s.on !== false
                    width: list.width; height: 22
                    opacity: on ? 1 : 0.45
                    Rectangle {
                        objectName: "q3Patch_" + rowItem.index
                        x: 4; anchors.verticalCenter: parent.verticalCenter
                        width: 22; height: 14; border.color: rowItem.on ? "#c8ccd1" : "#55595f"
                        color: Qt.rgba(rowItem.m[0], rowItem.m[1], rowItem.m[2], 1)
                        MouseArea { id: pma; anchors.fill: parent; hoverEnabled: true; onClicked: root.stroke(rowItem.index, { on: !rowItem.on }) }
                        ToolTip.visible: pma.containsMouse; ToolTip.delay: 500; ToolTip.text: rowItem.on ? "Leave this colour out for now" : "Use this colour again"
                    }
                    Text { x: 31; anchors.verticalCenter: parent.verticalCenter; text: rowItem.s.sub ? "−" : "+"; color: rowItem.s.sub ? "#ff6a5e" : "#5db2ff"; font.pixelSize: 14 }
                    Text {
                        x: 46; anchors.verticalCenter: parent.verticalCenter
                        text: rowItem.m.map(function(v) { return Math.round(v * 255) }).join("  ")
                        color: "#c8ccd1"; font.pixelSize: 11
                    }
                    ToolGlyph {
                        anchors.right: parent.right; anchors.rightMargin: 10; anchors.verticalCenter: parent.verticalCenter
                        width: 12; height: 12; kind: "trash"; tint: tma.containsMouse ? "#ffffff" : "#8d9299"
                        MouseArea {
                            id: tma
                            objectName: "q3Delete_" + rowItem.index
                            anchors.fill: parent; anchors.margins: -4; hoverEnabled: true
                            onClicked: root.stroke(rowItem.index, null)
                        }
                        ToolTip.visible: tma.containsMouse; ToolTip.delay: 500; ToolTip.text: "Remove this colour"
                    }
                }
            }
        }

        // ---- where they are ----
        ColumnLayout {
            Layout.alignment: Qt.AlignTop
            spacing: 4
            Canvas {
                id: plane
                objectName: "q3Plane"
                Layout.preferredWidth: 104; Layout.preferredHeight: 104
                property var v: root.d
                onVChanged: requestPaint()
                function px(u) { return width / 2 + u / 0.55 * width / 2 }      // blue at the right, red up
                function py(v) { return height / 2 - v / 0.55 * height / 2 }
                onPaint: {
                    var c = getContext("2d"); c.reset()
                    var n = 26, w = width / n, h = height / n
                    for (var i = 0; i < n; i++) for (var j = 0; j < n; j++) {
                        var u = ((i + 0.5) / n - 0.5) * 1.1, v = -((j + 0.5) / n - 0.5) * 1.1, y = 0.45
                        var r = y + 1.5748 * v, b = y + 1.8556 * u, g = (y - 0.2126 * r - 0.0722 * b) / 0.7152
                        function cl(x) { return Math.max(0, Math.min(1, x)) * 0.62 }
                        c.fillStyle = Qt.rgba(cl(r), cl(g), cl(b), 1)
                        c.fillRect(i * w, j * h, w + 0.5, h + 0.5)
                    }
                    if (!root.d) return
                    var luma = root.d.kind === "luma", tol = root.d.tol / 400 * root.tight
                    root.strokes.forEach(function(s) {
                        if (s.on === false) return
                        c.strokeStyle = s.sub ? "#ff4a3d" : "#ffffff"
                        s.colors.forEach(function(col) {
                            var p = root.yuv(col), x = plane.px(p[1]), y = plane.py(p[2])
                            c.lineWidth = 1; c.globalAlpha = 0.6
                            if (!luma) { c.beginPath(); c.arc(x, y, Math.max(1, tol / 0.55 * plane.width / 2), 0, 2 * Math.PI); c.stroke() }
                            c.globalAlpha = 1
                            c.fillStyle = Qt.rgba(col[0], col[1], col[2], 1)
                            c.beginPath(); c.arc(x, y, 2.5, 0, 2 * Math.PI); c.fill(); c.stroke()
                        })
                    })
                }
            }
            Canvas {
                id: bar
                objectName: "q3Bar"
                Layout.preferredWidth: 104; Layout.preferredHeight: 14
                property var v: root.d
                onVChanged: requestPaint()
                onPaint: {
                    var c = getContext("2d"); c.reset()
                    var g = c.createLinearGradient(0, 0, width, 0)
                    g.addColorStop(0, "#000000"); g.addColorStop(1, "#c8c8c8")
                    c.fillStyle = g; c.fillRect(0, 0, width, height)
                    if (!root.d) return
                    root.strokes.forEach(function(s) {
                        if (s.on === false) return
                        c.strokeStyle = s.sub ? "#ff4a3d" : "#ffffff"; c.fillStyle = s.sub ? "#ff4a3d" : "#3da0ff"
                        s.colors.forEach(function(col) {
                            var y = root.yuv(col)[0], lo = root.d.low / 100 * root.tight, hi = root.d.high / 100 * root.tight
                            c.globalAlpha = 0.15; c.fillRect((y - lo) * bar.width, 0, (lo + hi) * bar.width, bar.height)
                            c.globalAlpha = 1
                            c.beginPath(); c.moveTo(y * bar.width, 1); c.lineTo(y * bar.width, bar.height - 1); c.stroke()
                        })
                    })
                }
            }
        }
        Item { Layout.fillWidth: true }
    }

    Flow {
        Layout.fillWidth: true
        spacing: 10
        Value { name: "tol"; label: "Tolerance"; enabled: !!root.d && root.d.kind !== "luma"; tip: "Chroma Tolerance: how far from the picked colours the key goes" }
        Value { name: "soft"; label: "Softness"; enabled: !!root.d && (root.d.kind === "flat" || root.d.kind === "soft"); tip: "Chroma Softness: how gently it ends" }
        CheckBox {
            objectName: "q3Adaptive"
            text: "Adaptive"; font.pixelSize: 11; implicitHeight: 24
            enabled: !!root.d && (root.d.kind === "flat" || root.d.kind === "soft")
            checked: !!root.d && root.d.adaptive
            onToggled: root.edited("adaptive", checked)
            ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Adaptive Chroma Softness: less softness for greyish colours, so that they do not select every hue"
        }
        Value { name: "x"; label: "X"; from: -100; tip: "Moves the picked colours along the plane, left and right" }
        Value { name: "y"; label: "Y"; from: -100; tip: "Moves the picked colours along the plane, up and down" }
        Value { name: "angle"; label: "Angle"; from: -180; to: 180; tip: "Turns the picked colours around the middle of the plane" }
    }
    Flow {
        Layout.fillWidth: true
        spacing: 10
        Value { name: "low"; label: "Low"; tip: "How much darker than the picked colours the key goes" }
        Value { name: "high"; label: "High"; tip: "How much brighter than the picked colours the key goes" }
        Value { name: "lsoft"; label: "L. Soft"; enabled: !!root.d && root.d.kind !== "tight" }
        Value { name: "hsoft"; label: "H. Soft"; enabled: !!root.d && root.d.kind !== "tight" }
    }
}
