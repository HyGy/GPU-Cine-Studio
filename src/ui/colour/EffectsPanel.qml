import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "../components"
import "../components/PictureEffects.js" as PE

// Effects palette: the picture effects of the node (blur, mosaic, ...), the same ones
// the Effects tab has. They run from the top down before the node's colour corrections,
// where the node's qualifier / windows / object mask let them.
// Left: the node's effects and Add Effect, right: the values of the selected one.
Item {
    id: root
    property var store: null
    property string clipId: ""
    property string nodeId: ""
    readonly property var list: store && nodeId !== "" ? (store.revision, store.effects(clipId, nodeId)) : []
    readonly property int sel: store && nodeId !== "" ? (store.revision, store.selectedEffect(clipId, nodeId)) : -1
    readonly property var cur: sel >= 0 && sel < list.length ? list[sel] : null
    readonly property string curType: cur ? cur.type : ""
    readonly property var ranges: Edit.effectParamRanges()
    readonly property bool narrow: width < 460

    component Tool: Rectangle {
        id: tool
        property string glyph: ""
        property string tip: ""
        signal clicked()
        width: 20; height: 20; radius: 3
        opacity: enabled ? 1 : 0.3
        color: toolMa.containsMouse ? "#4a4d52" : "transparent"
        Text { anchors.centerIn: parent; text: tool.glyph; color: "#cfd3d8"; font.pixelSize: 11 }
        MouseArea {
            id: toolMa
            anchors.fill: parent; hoverEnabled: true
            Accessible.role: Accessible.Button
            Accessible.name: tool.tip
            Accessible.onPressAction: tool.clicked()
            onClicked: tool.clicked()
        }
        ToolTip.visible: toolMa.containsMouse; ToolTip.delay: 500; ToolTip.text: tool.tip
    }

    GridLayout {
        anchors.fill: parent
        columns: root.narrow ? 1 : 2
        columnSpacing: 1
        rowSpacing: 1

        ColumnLayout {
            Layout.fillWidth: true
            // narrow: over the values, as high as its rows need (three at most, then it scrolls)
            Layout.fillHeight: !root.narrow || root.list.length === 0
            Layout.preferredHeight: 34 + 30 * Math.min(3, root.list.length)
            Layout.maximumHeight: root.narrow && root.list.length > 0 ? 34 + 30 * Math.min(3, root.list.length) : Infinity
            Layout.preferredWidth: 1
            spacing: 0
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                color: "#2a2d31"
                Button {
                    id: addButton
                    objectName: "fxAdd"
                    anchors { left: parent.left; leftMargin: 6; verticalCenter: parent.verticalCenter }
                    text: "+ Add Effect"
                    implicitHeight: 26
                    font.pixelSize: 12
                    enabled: root.nodeId !== ""
                    onClicked: addMenu.open()
                    Menu {
                        id: addMenu
                        y: addButton.height
                        Repeater {
                            model: PE.list
                            delegate: MenuItem {
                                required property var modelData
                                objectName: "fxAdd_" + modelData.type
                                text: modelData.name
                                onTriggered: root.store.addEffect(root.clipId, root.nodeId, modelData.type)
                            }
                        }
                    }
                }
            }
            ListView {
                id: rows
                objectName: "fxList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: root.list.length
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                delegate: Rectangle {
                    id: row
                    required property int index
                    readonly property var fx: index < root.list.length ? root.list[index] : null
                    readonly property bool on: !!fx && fx.enabled
                    objectName: "fxRow_" + index
                    width: rows.width
                    height: 30
                    color: index === root.sel ? "#3a3e44" : (index % 2 ? "#26282c" : "#2a2c30")
                    MouseArea { anchors.fill: parent; onClicked: root.store.selectEffect(root.clipId, root.nodeId, row.index) }
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 6; anchors.rightMargin: 6
                        spacing: 2
                        Rectangle {
                            objectName: "fxOn_" + row.index
                            Layout.preferredWidth: 14; Layout.preferredHeight: 14; radius: 7
                            Layout.rightMargin: 6
                            color: row.on ? "#e07b39" : "#1b1c1f"; border.color: "#6d7177"
                            MouseArea {
                                id: onMa
                                anchors.fill: parent; anchors.margins: -4; hoverEnabled: true
                                Accessible.role: Accessible.Button
                                Accessible.name: "Effect on / off"
                                onClicked: root.store.toggleEffect(root.clipId, root.nodeId, row.index)
                            }
                            ToolTip.visible: onMa.containsMouse; ToolTip.delay: 500; ToolTip.text: row.on ? "Switch the effect off" : "Switch the effect on"
                        }
                        Text { Layout.fillWidth: true; text: row.fx ? PE.name(row.fx.type) : ""; color: row.on ? "#e8eaed" : "#80848a"; font.pixelSize: 12; elide: Text.ElideRight }
                        Tool { objectName: "fxUp_" + row.index; glyph: "\u25b2"; tip: "Move up (runs earlier)"; enabled: row.index > 0
                               onClicked: root.store.moveEffect(root.clipId, root.nodeId, row.index, -1) }
                        Tool { objectName: "fxDown_" + row.index; glyph: "\u25bc"; tip: "Move down (runs later)"; enabled: row.index < root.list.length - 1
                               onClicked: root.store.moveEffect(root.clipId, root.nodeId, row.index, 1) }
                        Tool { objectName: "fxRemove_" + row.index; glyph: "\u2715"; tip: "Remove the effect"
                               onClicked: root.store.removeEffect(root.clipId, root.nodeId, row.index) }
                    }
                }
                Text {
                    anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
                    visible: root.list.length === 0
                    text: "No effects on this node. A window, qualifier or object mask of the node limits them to a part of the picture."
                    color: "#888888"; font.pixelSize: 11; wrapMode: Text.WordWrap
                }
            }
        }

        Flickable {
            id: values
            visible: root.list.length > 0 || !root.narrow
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredWidth: 1
            clip: true
            contentHeight: sliders.height + 16
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            Column {
                id: sliders
                x: 10; y: 8
                width: values.width - 24
                spacing: 8
                enabled: !!root.cur && root.cur.enabled
                opacity: enabled ? 1 : 0.5
                Repeater {
                    model: PE.params(root.curType).filter(function(p) { return typeof p[2] === "boolean" })
                    delegate: CheckBox {
                        required property var modelData
                        objectName: "fx_" + modelData[0]
                        implicitHeight: 24
                        font.pixelSize: 12
                        text: modelData[1]
                        checked: !!root.cur && (root.cur.params[modelData[0]] !== undefined ? root.cur.params[modelData[0]] : modelData[2])
                        onToggled: {
                            root.store.setEffectValue(root.clipId, root.nodeId, root.sel, modelData[0], checked)
                            root.store.flush()
                        }
                    }
                }
                Repeater {
                    model: PE.params(root.curType).filter(function(p) { return typeof p[2] !== "boolean" })
                    delegate: ColourSlider {
                        required property var modelData
                        readonly property var range: root.ranges[root.curType + "." + modelData[0]]
                        objectName: "fx_" + modelData[0]
                        width: sliders.width
                        label: modelData[1]
                        from: range ? range.from : 0
                        to: range ? range.to : 100
                        decimals: 1
                        defaultValue: modelData[2]
                        value: root.cur && root.cur.params[modelData[0]] !== undefined ? root.cur.params[modelData[0]] : modelData[2]
                        function put(v) { root.store.setEffectValue(root.clipId, root.nodeId, root.sel, modelData[0], v) }
                        onGestureStarted: root.store.held = true
                        onMoved: function(v) { put(v) }
                        onGestureFinished: { root.store.held = false; root.store.flush() }
                        onTyped: function(v) { put(v); root.store.flush() }
                        onResetRequested: { put(modelData[2]); root.store.flush() }
                    }
                }
            }
        }
    }
}
