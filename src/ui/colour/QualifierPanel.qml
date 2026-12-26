import QtQuick
import QtQuick.Controls
import "../components"
import QtQuick.Layouts
import VideoEditor 1.0

// Qualifier palette (Resolve: Qualifier - HSL / RGB / Luminance / 3D): the node's
// qualifier, in the clip's grade (ColourStaticStore). Left: the picker tools and
// the range rows; right: Matte Finesse (pages 1 and 2).
Item {
    id: root
    property var store: null
    property string clipId: ""
    property string nodeId: ""

    readonly property var q: store && nodeId !== "" ? (store.revision, store.qualifier(clipId, nodeId)) : null
    readonly property string mode: q ? q.mode : "hsl"

    function set(path, value) { if (store && nodeId !== "") store.setQualifier(clipId, nodeId, path, value) }
    // 3D: the monitor's side of it is in ColourLayout
    property bool showPaths: String(Backend.getSetting("colour/qualifierPaths", true)) === "true"
    property bool autoBw: String(Backend.getSetting("colour/qualifierAutoBw", false)) === "true"
    // Matte Finesse always sits beside the ranges (Resolve), never under them
    readonly property bool narrow: false

    // a slider row of Matte Finesse: label + value on one line, a thin track under it
    component FinesseSlider: Item {
        id: fs
        property string label: ""
        property string path: ""
        property real from: 0
        property real to: 100
        property real def: 0
        property int decimals: 1
        readonly property real value: root.q ? root.q.finesse[path] : def
        objectName: "finesse_" + path
        Layout.fillWidth: true
        implicitHeight: 36
        Text { text: fs.label; color: "#c8ccd1"; font.pixelSize: 12; anchors.left: parent.left; anchors.top: parent.top }
        Text { text: fs.value.toFixed(fs.decimals); color: "#e8eaed"; font.pixelSize: 12; anchors.right: parent.right; anchors.top: parent.top }
        Rectangle {
            id: track
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom; anchors.bottomMargin: 6
            height: 3; radius: 1.5; color: "#1a1c1f"; border.color: "#46494e"
            Rectangle { width: Math.max(0, (fs.value - fs.from) / (fs.to - fs.from) * parent.width); height: parent.height; color: "#d8dadd"; radius: 1.5
                        visible: fs.from >= 0 }
            Rectangle {
                width: 9; height: 5; radius: 2; color: "#ffffff"
                anchors.verticalCenter: parent.verticalCenter
                x: (fs.value - fs.from) / (fs.to - fs.from) * (parent.width - width)
            }
        }
        MouseArea {
            anchors.fill: parent
            function at(x) { return Math.max(fs.from, Math.min(fs.to, fs.from + x / width * (fs.to - fs.from))) }
            onPressed: function(m) { root.set("finesse." + fs.path, at(m.x)) }
            onPositionChanged: function(m) { if (pressed) root.set("finesse." + fs.path, at(m.x)) }
            onDoubleClicked: root.set("finesse." + fs.path, fs.def)
        }
        WheelStep {
            slider: null
            onStepped: function(n) {
                var st = fs.to - fs.from >= 100 ? 1 : (fs.to - fs.from) / 100
                var v = Math.max(fs.from, Math.min(fs.to, fs.value + n * st))
                root.set("finesse." + fs.path, fs.decimals === 0 ? Math.round(v) : v)
            }
        }
    }

    // one range row: switch, name, reset, the bar, and its four fields
    component RangeRow: ColumnLayout {
        id: rr
        property string row: "hue"
        property string title: "Hue"
        readonly property var v: root.q ? root.q[row] : ({})
        readonly property bool isHue: row === "hue"
        objectName: "qualRow_" + row
        Layout.fillWidth: true
        spacing: 2
        RowLayout {
            Layout.fillWidth: true
            Switch {
                objectName: "qualSwitch_" + rr.row
                checked: !!rr.v.on
                implicitHeight: 22
                scale: 0.75
                onToggled: root.set(rr.row + ".on", checked)
            }
            Text { text: rr.title; color: "#e8eaed"; font.pixelSize: 13 }
            Item { Layout.fillWidth: true }
            ToolButton {
                text: "↺"; font.pixelSize: 14; implicitHeight: 22; implicitWidth: 24
                ToolTip.visible: hovered; ToolTip.text: "Reset " + rr.title
                onClicked: root.store.resetQualifierRow(root.clipId, root.nodeId, rr.row)
            }
        }
        QualifierBar {
            objectName: "qualBar_" + rr.row
            Layout.fillWidth: true
            Layout.preferredHeight: 28
            kind: rr.row
            v: rr.v
            onChanged: function(prop, value) { root.set(rr.row + "." + prop, prop === "on" ? value > 0 : Math.round(value * 10) / 10) }
        }
        Flow {
            Layout.fillWidth: true
            layoutDirection: Qt.LeftToRight
            spacing: 10
            Repeater {
                model: rr.isHue ? [["center", "Center"], ["width", "Width"], ["soft", "Soft"], ["sym", "Sym"]]
                                : [["low", "Low"], ["high", "High"], ["lsoft", "L. Soft"], ["hsoft", "H. Soft"]]
                delegate: ValueField {
                    required property var modelData
                    objectName: "qual_" + rr.row + "_" + modelData[0]
                    label: modelData[1]
                    boxWidth: 48
                    // Sym is stored as -100..100 and shown as in Resolve: 50 = both sides the same
                    readonly property bool sym: modelData[0] === "sym"
                    from: sym ? -100 : 0; to: 100
                    scale: sym ? 0.5 : 1; shift: sym ? 50 : 0
                    decimals: 1
                    enabled: !!rr.v.on
                    tip: sym ? "Which side of the hue range has the steeper soft edge: below 50 the right one, above 50 the left one" : ""
                    value: rr.v[modelData[0]] || 0
                    defaultValue: (root.store ? root.store.qualifierDefaults[rr.row][modelData[0]] : 0)
                    onMoved: function(x) { root.set(rr.row + "." + modelData[0], x) }
                    onTyped: function(x) { root.set(rr.row + "." + modelData[0], x) }
                    onResetRequested: root.set(rr.row + "." + modelData[0], defaultValue)
                }
            }
        }
    }

    // Matte Finesse stays beside the ranges: below this width the palette scrolls sideways
    // instead of squeezing the ranges (Resolve keeps the layout too)
    readonly property int minContentWidth: 640
    Flickable {
        id: qualFlick
        objectName: "qualifierFlick"
        anchors.fill: parent
        contentWidth: Math.max(width, root.minContentWidth)
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds
        interactive: contentWidth > width
        clip: true
        ScrollBar.horizontal: ScrollBar { policy: qualFlick.contentWidth > qualFlick.width ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
    GridLayout {
        width: qualFlick.contentWidth
        height: qualFlick.height
        columns: root.narrow ? 1 : 3
        rowSpacing: 0
        columnSpacing: 0

        // ---- left: tools + ranges ----
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 4

            // picker tools (Resolve: picker, picker -, picker +, feather -, feather +, invert)
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 32
                color: "#2a2d31"
                Row {
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left; anchors.leftMargin: 6
                    spacing: 4
                    Repeater {
                        model: root.mode === "3d"
                               ? [["picker", "Picker: a line over the colours to select; with Alt or Ctrl it takes them out"],
                                  ["pickerMinus", "Picker Subtract"], ["pickerPlus", "Picker Add"]]
                               : [["picker", "Picker"], ["pickerMinus", "Picker Subtract"], ["pickerPlus", "Picker Add"],
                                  ["featherMinus", "Feather Subtract"], ["featherPlus", "Feather Add"]]
                        delegate: Rectangle {
                            required property var modelData
                            objectName: "qualTool_" + modelData[0]
                            readonly property bool on: root.q && root.q.tool === modelData[0]
                            width: 28; height: 24; radius: 3
                            color: on ? "#3b3f45" : (tma.containsMouse ? "#2d3035" : "transparent")
                            ToolGlyph { anchors.centerIn: parent; width: 16; height: 16; kind: modelData[0]; tint: parent.on ? "#ffffff" : "#aeb3b9" }
                            MouseArea { id: tma; anchors.fill: parent; hoverEnabled: true; onClicked: root.set("tool", parent.on ? "" : modelData[0]) }
                            ToolTip.visible: tma.containsMouse; ToolTip.delay: 500
                            ToolTip.text: modelData[1] + (on ? " - click again to stop picking (or Esc)" : " - then click / drag on the monitor")
                        }
                    }
                    Rectangle {
                        objectName: "qualInvert"
                        readonly property bool on: root.q && root.q.invert
                        width: 28; height: 24; radius: 3
                        color: on ? "#3b3f45" : (ima.containsMouse ? "#2d3035" : "transparent")
                        ToolGlyph { anchors.centerIn: parent; width: 16; height: 16; kind: "invert"; tint: parent.on ? "#ffffff" : "#aeb3b9" }
                        MouseArea { id: ima; anchors.fill: parent; hoverEnabled: true; onClicked: root.set("invert", !root.q.invert) }
                        ToolTip.visible: ima.containsMouse; ToolTip.delay: 500; ToolTip.text: "Invert"
                    }
                }
                Row {
                    visible: root.mode === "3d"
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.right: parent.right; anchors.rightMargin: 6
                    spacing: 2
                    CheckBox {
                        objectName: "qual3dShowPaths"
                        text: "Paths"; font.pixelSize: 11; implicitHeight: 24; checked: root.showPaths
                        onToggled: { root.showPaths = checked; Backend.setSetting("colour/qualifierPaths", checked) }
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Show Paths: the lines drawn, on the monitor (they do not change the key)"
                    }
                    CheckBox {
                        objectName: "qual3dAutoBw"
                        text: "Auto B/W"; font.pixelSize: 11; implicitHeight: 24; checked: root.autoBw
                        onToggled: { root.autoBw = checked; Backend.setSetting("colour/qualifierAutoBw", checked) }
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Auto-B/W Highlight: the monitor shows the matte while a line is drawn"
                    }
                }
            }

            Flickable {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentHeight: rows.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                ColumnLayout {
                    id: rows
                    width: parent.width - 12
                    x: 4
                    spacing: 6
                    RangeRow { visible: root.mode === "hsl"; row: "hue"; title: "Hue" }
                    RangeRow { visible: root.mode === "hsl"; row: "sat"; title: "Saturation" }
                    RangeRow { visible: root.mode === "hsl" || root.mode === "lum"; row: "lum"; title: "Luminance" }
                    RangeRow { visible: root.mode === "rgb"; row: "red"; title: "Red" }
                    RangeRow { visible: root.mode === "rgb"; row: "green"; title: "Green" }
                    RangeRow { visible: root.mode === "rgb"; row: "blue"; title: "Blue" }
                    Qualifier3D {
                        objectName: "qualifier3d"
                        visible: root.mode === "3d"
                        Layout.fillWidth: true
                        d: root.q ? root.q.d3 : null
                        defaults: root.store ? root.store.qualifierDefaults.d3 : ({})
                        onEdited: function(name, value) { root.set("d3." + name, value) }
                        onStroke: function(index, patch) { root.store.setStroke(root.clipId, root.nodeId, index, patch) }
                    }
                }
            }
        }

        Rectangle { visible: !root.narrow; Layout.fillHeight: true; Layout.preferredWidth: 1; color: "#1d1d1d" }

        // ---- right: Matte Finesse ----
        ColumnLayout {
            Layout.preferredWidth: root.narrow ? -1 : 230
            Layout.maximumWidth: root.narrow ? 100000 : 260
            Layout.fillWidth: root.narrow
            Layout.fillHeight: !root.narrow
            Layout.preferredHeight: root.narrow ? 130 : -1
            Layout.leftMargin: 10
            Layout.rightMargin: 8
            spacing: 2
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                Text { text: "Matte Finesse"; color: "#e8eaed"; font.pixelSize: 13; Layout.fillWidth: true }
                Row {
                    Repeater {
                        model: [1, 2]
                        delegate: Rectangle {
                            required property int modelData
                            objectName: "finessePage_" + modelData
                            readonly property bool on: root.q && root.q.finessePage === modelData
                            width: 34; height: 22
                            color: on ? "#16181b" : "#2d3035"; border.color: "#46494e"
                            Text { anchors.centerIn: parent; text: modelData; color: parent.on ? "#ffffff" : "#aeb3b9"; font.pixelSize: 12 }
                            MouseArea { anchors.fill: parent; onClicked: root.set("finessePage", modelData) }
                        }
                    }
                }
            }
            Flickable {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentHeight: fin.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                ColumnLayout {
                    id: fin
                    width: parent.width
                    spacing: 0
                    readonly property bool p1: !root.q || root.q.finessePage === 1
                    FinesseSlider { visible: fin.p1; label: "Pre-Filter"; path: "preFilter" }
                    FinesseSlider { visible: fin.p1; label: "Clean Black"; path: "cleanBlack" }
                    FinesseSlider { visible: fin.p1; label: "Clean White"; path: "cleanWhite" }
                    FinesseSlider { visible: fin.p1; label: "Black Clip"; path: "blackClip" }
                    FinesseSlider { visible: fin.p1; label: "White Clip"; path: "whiteClip"; def: 100 }
                    FinesseSlider { visible: fin.p1; label: "Blur Radius"; path: "blurRadius" }
                    FinesseSlider { visible: fin.p1; label: "In/Out Ratio"; path: "inOutRatio"; from: -100; to: 100 }
                    FinesseSlider { visible: !fin.p1; label: "Denoise"; path: "denoise" }
                    RowLayout {
                        visible: !fin.p1
                        Layout.fillWidth: true
                        Layout.preferredHeight: 34
                        Text { text: "Morph Mode"; color: "#c8ccd1"; font.pixelSize: 12; Layout.fillWidth: true }
                        ComboBox {
                            objectName: "finesseMorph"
                            implicitHeight: 24; implicitWidth: 100; font.pixelSize: 11
                            model: ["Shrink", "Grow", "Open", "Close"]
                            currentIndex: root.q ? ["shrink", "grow", "open", "close"].indexOf(root.q.finesse.morph) : 0
                            onActivated: root.set("finesse.morph", ["shrink", "grow", "open", "close"][currentIndex])
                        }
                    }
                    FinesseSlider { visible: !fin.p1; label: "Radius"; path: "radius" }
                    FinesseSlider { visible: !fin.p1; label: "Iterations"; path: "iterations"; from: 1; to: 10; def: 1; decimals: 0 }
                    FinesseSlider { visible: !fin.p1; label: "Shadow"; path: "shadow"; def: 100 }
                    FinesseSlider { visible: !fin.p1; label: "Midtone"; path: "midtone"; def: 100 }
                    FinesseSlider { visible: !fin.p1; label: "Highlight"; path: "highlight"; def: 100 }
                    FinesseSlider { visible: !fin.p1; label: "Post-Filter"; path: "postFilter" }
                }
            }
        }
    }
    }
}
