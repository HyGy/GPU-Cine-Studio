import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Window palette (Resolve: Window): the node's windows, in the clip's grade
// (ColourStaticStore).
// Left: + Linear / Circle / Polygon / Curve / Gradient, Delete and the list of
// the node's windows; right: Transform and Softness of the selected window.
// The selected window is drawn (and can be dragged) on the monitor by
// WindowOverlay.
Item {
    id: root
    property var store: null
    property string clipId: ""
    property string nodeId: ""

    readonly property var wins: store && nodeId !== "" ? (store.revision, store.windows(clipId, nodeId)) : []
    readonly property int sel: store && nodeId !== "" ? (store.revision, store.selectedWindow(clipId, nodeId)) : -1
    readonly property var cur: sel >= 0 && sel < wins.length ? wins[sel] : null

    function setProp(prop, value) { if (store && cur) store.setWindow(clipId, nodeId, sel, prop, value) }
    // a narrow panel puts Transform / Softness under the list, and the shape buttons lose their text
    readonly property bool narrow: width < 640
    // measured on the row's own space: Transform / Softness beside it takes its part of the width
    readonly property int propsWidth: 300
    readonly property real rowWidth: narrow ? width : width - propsWidth - 1
    readonly property bool iconOnly: rowWidth < 540
    readonly property bool tiny: rowWidth < 300          // the "+" goes too

    component Field: ValueField {
        id: vf
        property string prop: ""
        property real def: 50
        property bool used: true             // the window's shape has this value
        objectName: "win_" + prop
        boxWidth: 64
        decimals: 2
        from: 0; to: 100
        enabled: !!root.cur && used
        value: root.cur ? root.cur[prop] : def
        defaultValue: def
        onMoved: function(v) { root.setProp(vf.prop, v) }
        onTyped: function(v) { root.setProp(vf.prop, v) }
        onResetRequested: root.setProp(vf.prop, vf.def)
        Layout.alignment: Qt.AlignRight
    }

    GridLayout {
        anchors.fill: parent
        columns: root.narrow ? 1 : 3
        rowSpacing: 0
        columnSpacing: 0

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: root.narrow ? 110 : 0
            Layout.minimumWidth: 0
            spacing: 0
            // shape buttons + Delete
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                color: "#2a2d31"
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 6; anchors.rightMargin: 6
                    spacing: 2
                    Repeater {
                        model: [["linear", "Linear", "winLinear"], ["circle", "Circle", "winCircle"], ["polygon", "Polygon", "winPolygon"],
                                ["curve", "Curve", "winCurve"], ["gradient", "Gradient", "winGradient"]]
                        delegate: ToolButton {
                            required property var modelData
                            objectName: "winAdd_" + modelData[0]
                            implicitHeight: 28
                            enabled: root.nodeId !== ""
                            contentItem: Row {
                                spacing: 4
                                Text { visible: !root.tiny; text: "+"; color: "#cfd3d8"; font.pixelSize: 11; anchors.top: parent.top }
                                ToolGlyph { width: 15; height: 15; kind: modelData[2]; anchors.verticalCenter: parent.verticalCenter }
                                Text { text: modelData[1]; color: "#e8eaed"; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter
                                       visible: !root.iconOnly }
                            }
                            onClicked: root.store.addWindow(root.clipId, root.nodeId, modelData[0])
                            ToolTip.visible: hovered && root.iconOnly; ToolTip.text: modelData[1]
                        }
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        objectName: "winDelete"
                        text: "Delete"
                        implicitHeight: 26
                        font.pixelSize: 12
                        enabled: !!root.cur
                        onClicked: root.store.deleteWindow(root.clipId, root.nodeId)
                    }
                }
            }
            // the node's windows
            ListView {
                id: list
                objectName: "windowList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: root.wins.length
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                delegate: Rectangle {
                    id: rowItem
                    required property int index
                    readonly property var w: root.wins[index]
                    objectName: "windowRow_" + index
                    width: list.width
                    height: 34
                    color: index === root.sel ? "#3a3e44" : (index % 2 ? "#26282c" : "#2a2c30")
                    MouseArea { anchors.fill: parent; onClicked: root.store.selectWindow(root.clipId, root.nodeId, rowItem.index) }
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8; anchors.rightMargin: 8
                        spacing: 8
                        ToolGlyph { width: 18; height: 18; kind: rowItem.w ? ({ linear: "winLinear", circle: "winCircle", polygon: "winPolygon",
                                    curve: "winCurve", gradient: "winGradient" })[rowItem.w.type] : "winLinear"
                                    tint: rowItem.w && rowItem.w.on ? "#ffffff" : "#6d7177" }
                        Text { text: rowItem.w ? rowItem.w.name || ({ linear: "Linear", circle: "Circle", polygon: "Polygon", curve: "Curve", gradient: "Gradient" })[rowItem.w.type] || "" : ""; color: rowItem.w && rowItem.w.on ? "#e8eaed" : "#80848a"; font.pixelSize: 12; Layout.fillWidth: true }
                        // invert / on: small toggles like Resolve's list buttons
                        Rectangle {
                            objectName: "winInvert_" + rowItem.index
                            width: 24; height: 20; radius: 3
                            color: rowItem.w && rowItem.w.invert ? "#5b6b80" : "#1f2124"; border.color: "#4a4d52"
                            ToolGlyph { anchors.centerIn: parent; width: 13; height: 13; kind: "invert" }
                            MouseArea { anchors.fill: parent; onClicked: root.store.setWindow(root.clipId, root.nodeId, rowItem.index, "invert", !rowItem.w.invert) }
                            ToolTip.visible: false
                        }
                        Rectangle {
                            objectName: "winOn_" + rowItem.index
                            width: 24; height: 20; radius: 3
                            color: rowItem.w && rowItem.w.on ? "#d08a2e" : "#1f2124"; border.color: "#4a4d52"
                            Text { anchors.centerIn: parent; text: "●"; color: rowItem.w && rowItem.w.on ? "#ffffff" : "#6d7177"; font.pixelSize: 10 }
                            MouseArea { anchors.fill: parent; onClicked: root.store.setWindow(root.clipId, root.nodeId, rowItem.index, "on", !rowItem.w.on) }
                        }
                    }
                }
                Text {
                    anchors.centerIn: parent
                    visible: root.wins.length === 0
                    text: root.nodeId === "" ? "Select a node." : "No windows on this node. Add one with the buttons above."
                    color: "#6d7177"; font.pixelSize: 12
                }
            }
        }

        Rectangle { visible: !root.narrow; Layout.fillHeight: true; Layout.preferredWidth: 1; color: "#1d1d1d" }

        // Transform + Softness of the selected window
        Flickable {
            Layout.preferredWidth: root.narrow ? -1 : root.propsWidth
            Layout.fillWidth: root.narrow
            Layout.fillHeight: true
            Layout.preferredHeight: root.narrow ? 150 : -1
            clip: true
            contentHeight: props.implicitHeight + 8
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            ColumnLayout {
                id: props
                x: 12
                width: parent.width - 24
                spacing: 4
                opacity: root.cur ? 1 : 0.5
                Text { text: "Transform"; color: "#e8eaed"; font.pixelSize: 13; Layout.topMargin: 6 }
                GridLayout {
                    columns: 2
                    columnSpacing: 14; rowSpacing: 4
                    Layout.fillWidth: true
                    Field { label: "Size"; prop: "size" }
                    Field { label: "Aspect"; prop: "aspect" }
                    Field { label: "Pan"; prop: "pan" }
                    Field { label: "Tilt"; prop: "tilt" }
                    Field { label: "Rotate"; prop: "rotate"; def: 0; from: -180; to: 180 }
                    Field { label: "Opacity"; prop: "opacity"; def: 100 }
                }
                Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#55585d"; Layout.topMargin: 6; Layout.bottomMargin: 2 }
                Text { text: "Softness"; color: "#e8eaed"; font.pixelSize: 13 }
                GridLayout {
                    id: softGrid
                    columns: 2
                    columnSpacing: 14; rowSpacing: 4
                    Layout.fillWidth: true
                    // like Resolve: Linear has a softness for each side, Polygon and Curve one inside and one
                    // outside the edge, Circle and Gradient a single one
                    readonly property string shape: root.cur ? root.cur.type : ""
                    readonly property bool sides: shape === "linear"
                    readonly property bool drawn: shape === "polygon" || shape === "curve"
                    Field { label: "Soft 1"; prop: "soft1"; def: softGrid.shape === "gradient" ? 25 : 5; used: !softGrid.drawn
                            tip: softGrid.sides ? "Softness of the top edge" : softGrid.drawn ? "Polygon and Curve windows have Inside and Outside" : "Softness of the edge" }
                    Field { label: "Soft 2"; prop: "soft2"; def: 5; used: softGrid.sides; tip: used ? "Softness of the bottom edge" : "Only for Linear windows" }
                    Field { label: "Soft 3"; prop: "soft3"; def: 5; used: softGrid.sides; tip: used ? "Softness of the left edge" : "Only for Linear windows" }
                    Field { label: "Soft 4"; prop: "soft4"; def: 5; used: softGrid.sides; tip: used ? "Softness of the right edge" : "Only for Linear windows" }
                    Field { label: "Inside"; prop: "inside"; def: 0; used: softGrid.drawn; tip: used ? "How far the edge fades inwards" : "Only for Polygon and Curve windows" }
                    Field { label: "Outside"; prop: "outside"; def: 5; used: softGrid.drawn; tip: used ? "How far the edge fades outwards" : "Only for Polygon and Curve windows" }
                }
            }
        }
    }
}
