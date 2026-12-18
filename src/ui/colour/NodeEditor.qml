import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The grade's node chain (Colour tab, bottom left):
//   [Source] -> 1 -> 2 -> ... -> [Output]
// Click selects, drag reorders, the box's switch enables/disables the node,
// "+" adds a corrector after the selected node, the menu adds a LUT node,
// Delete (or the context menu) removes. The whole grade has its own switch and
// "Reset grade" (after a confirmation) removes it. All edits go through
// GradeOps = one undo step each.
Rectangle {
    id: root

    property var timelinePanel: null
    property var ops: null
    property string clipId: ""
    property string clipName: ""
    property string selectedNodeId: ""
    property alias resetDialog: resetDialog
    readonly property var grade: {
        timelinePanel ? timelinePanel.effectsRevision : 0
        ops ? ops.clipId : ""
        return ops && clipId !== "" ? ops.grade() : null
    }
    readonly property var nodes: grade ? grade.nodes : []

    color: palette.window
    border.color: "#1d1d1d"
    border.width: 1

    // Keep the selection valid: the first node when the selected one is gone.
    function ensureSelection() {
        var ids = []
        for (var i = 0; i < nodes.length; i++) ids.push(nodes[i].id)
        if (ids.indexOf(selectedNodeId) < 0) selectedNodeId = ids.length ? ids[0] : ""
    }
    onNodesChanged: ensureSelection()
    onClipIdChanged: { selectedNodeId = ""; ensureSelection() }

    function addAfterSelected(type) {
        if (clipId === "") return
        var id = ops.addNode(type, selectedNodeId)
        if (id !== "") selectedNodeId = id
    }
    function deleteSelected() {
        if (selectedNodeId === "") return
        var idx = ops.nodeIndex(grade, selectedNodeId)
        var next = nodes.length > 1 ? nodes[idx > 0 ? idx - 1 : 1].id : ""
        ops.removeNode(selectedNodeId)
        selectedNodeId = next
        ensureSelection()
    }

    Dialog {
        id: resetDialog
        objectName: "resetGradeDialog"
        title: "Reset grade"
        modal: true
        anchors.centerIn: Overlay.overlay
        standardButtons: Dialog.Yes | Dialog.No
        Text {
            text: "Remove the whole grade of this clip (all nodes)?"
            color: palette.windowText
        }
        onAccepted: root.ops.resetGrade()
    }

    Menu {
        id: addMenu
        objectName: "addNodeMenu"
        MenuItem { text: "Corrector node"; onTriggered: root.addAfterSelected("corrector") }
        MenuItem { text: "LUT node (3D LUT)"; onTriggered: root.addAfterSelected("lut3d") }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 5
        spacing: 4

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 26
            color: "#3d3d3d"
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 4
                spacing: 6
                Text {
                    text: "Nodes"
                    color: "white"
                    font.pixelSize: 13
                    font.bold: true
                }
                Text {
                    Layout.fillWidth: true
                    text: root.clipName
                    color: "#aaaaaa"
                    font.pixelSize: 11
                    elide: Text.ElideMiddle
                }
                Switch {
                    id: gradeSwitch
                    objectName: "gradeSwitch"
                    visible: !!root.grade
                    text: "Grade"
                    checked: root.grade ? root.grade.enabled : false
                    font.pixelSize: 11
                    implicitHeight: 22
                    onToggled: root.ops.toggleGrade()
                }
                Button {
                    objectName: "addCorrectorButton"
                    text: "+"
                    enabled: root.clipId !== ""
                    implicitWidth: 28; implicitHeight: 22
                    font.pixelSize: 13
                    ToolTip.visible: hovered
                    ToolTip.text: "Add a corrector node after the selected one"
                    onClicked: root.addAfterSelected("corrector")
                }
                Button {
                    objectName: "addMenuButton"
                    text: "Add ▾"
                    enabled: root.clipId !== ""
                    implicitHeight: 22
                    font.pixelSize: 11
                    onClicked: addMenu.popup(x, y + height)
                }
                Button {
                    objectName: "resetGradeButton"
                    text: "Reset grade"
                    enabled: !!root.grade
                    implicitHeight: 22
                    font.pixelSize: 11
                    onClicked: resetDialog.open()
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.clipId === ""
            text: "Select a clip to grade it."
            color: "#888888"
            font.pixelSize: 11
        }

        Flickable {
            id: chainView
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.clipId !== ""
            clip: true
            contentWidth: chain.width + 20
            contentHeight: height
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.horizontal: ScrollBar {}

            Item {
                id: chain
                objectName: "nodeChain"
                x: 10
                width: (root.nodes.length + 2) * slot
                height: chainView.height
                focus: true
                activeFocusOnTab: true

                readonly property int boxW: 92
                readonly property int boxH: 70
                readonly property int gap: 34
                readonly property int slot: boxW + gap
                readonly property int topY: Math.max(4, (chainView.height - 24 - boxH) / 2)

                Keys.onDeletePressed: root.deleteSelected()
                Keys.onBackPressed: root.deleteSelected()

                // connection lines + arrows (slot i: Source = 0, nodes 1..n, Output = n+1)
                Repeater {
                    model: root.nodes.length + 1
                    delegate: Item {
                        required property int index
                        x: index * chain.slot + chain.boxW
                        y: chain.topY + chain.boxH / 2
                        width: chain.gap
                        height: 1
                        Rectangle { width: parent.width - 6; height: 2; y: -1; color: "#6a6f76" }
                        Text { x: parent.width - 10; y: -8; text: "▶"; color: "#6a6f76"; font.pixelSize: 11 }
                    }
                }

                // Source
                Rectangle {
                    x: 0; y: chain.topY
                    width: chain.boxW; height: chain.boxH
                    radius: 4
                    color: "#26292d"; border.color: "#4a4f56"
                    Text { anchors.centerIn: parent; text: "Source"; color: "#aaaaaa"; font.pixelSize: 12 }
                }
                // Output
                Rectangle {
                    x: (root.nodes.length + 1) * chain.slot; y: chain.topY
                    width: chain.boxW; height: chain.boxH
                    radius: 4
                    color: "#26292d"; border.color: "#4a4f56"
                    Text { anchors.centerIn: parent; text: "Output"; color: "#aaaaaa"; font.pixelSize: 12 }
                }

                Repeater {
                    model: root.nodes
                    delegate: Rectangle {
                        id: box
                        required property var modelData
                        required property int index
                        objectName: "nodeBox_" + modelData.id
                        readonly property bool selected: modelData.id === root.selectedNodeId
                        property bool dragging: false
                        property real dragDx: 0
                        readonly property real slotX: (index + 1) * chain.slot
                        x: slotX + (dragging ? dragDx : 0)
                        y: chain.topY
                        z: dragging ? 10 : 1
                        width: chain.boxW; height: chain.boxH
                        radius: 4
                        color: selected ? "#33404d" : "#2b2e33"
                        border.color: selected ? "#3daee9" : "#4a4f56"
                        border.width: selected ? 2 : 1
                        opacity: (modelData.enabled && (root.grade ? root.grade.enabled : true)) ? 1.0 : 0.5

                        Behavior on x { enabled: !box.dragging; NumberAnimation { duration: 90 } }

                        // number badge
                        Rectangle {
                            x: 5; y: 5
                            width: 20; height: 20; radius: 10
                            color: box.selected ? "#3daee9" : "#4a4f56"
                            Text { anchors.centerIn: parent; text: box.index + 1; color: "white"; font.pixelSize: 11; font.bold: true }
                        }
                        // enable toggle
                        Rectangle {
                            id: enableDot
                            objectName: "nodeEnable_" + box.modelData.id
                            x: parent.width - 24; y: 5
                            width: 18; height: 18; radius: 3
                            color: box.modelData.enabled ? "#2e7d32" : "#3a3a3a"
                            border.color: "#6a6f76"
                            Text { anchors.centerIn: parent; text: box.modelData.enabled ? "✓" : ""; color: "white"; font.pixelSize: 12 }
                            MouseArea {
                                anchors.fill: parent
                                anchors.margins: -2
                                onClicked: root.ops.toggleNode(box.modelData.id)
                            }
                        }
                        Text {
                            x: 6; y: 30
                            width: parent.width - 12
                            text: box.modelData.type === "lut3d" ? "LUT" : "Corrector"
                            color: "#dddddd"; font.pixelSize: 12
                            elide: Text.ElideRight
                        }
                        Text {
                            x: 6; y: 48
                            width: parent.width - 12
                            text: box.modelData.label || ""
                            color: "#8a8f96"; font.pixelSize: 10
                            elide: Text.ElideRight
                        }

                        MouseArea {
                            id: boxMouse
                            anchors.fill: parent
                            z: -1
                            acceptedButtons: Qt.LeftButton | Qt.RightButton
                            preventStealing: true
                            property real pressX: 0
                            onPressed: function(mouse) {
                                root.selectedNodeId = box.modelData.id
                                chain.forceActiveFocus()
                                pressX = mapToItem(chain, mouse.x, 0).x
                                box.dragDx = 0
                                if (mouse.button === Qt.RightButton) nodeMenu.popup()
                            }
                            onPositionChanged: function(mouse) {
                                if (!(mouse.buttons & Qt.LeftButton)) return
                                var dx = mapToItem(chain, mouse.x, 0).x - pressX
                                if (!box.dragging && Math.abs(dx) > 8) box.dragging = true
                                if (box.dragging) box.dragDx = dx
                            }
                            onReleased: function(mouse) {
                                if (!box.dragging) return
                                var to = Math.round((box.slotX + box.dragDx) / chain.slot) - 1
                                box.dragging = false
                                box.dragDx = 0
                                root.ops.moveNode(box.modelData.id, to)
                            }
                            onCanceled: { box.dragging = false; box.dragDx = 0 }
                        }

                        Menu {
                            id: nodeMenu
                            MenuItem {
                                text: box.modelData.enabled ? "Disable node" : "Enable node"
                                onTriggered: root.ops.toggleNode(box.modelData.id)
                            }
                            MenuItem {
                                text: "Move left"
                                enabled: box.index > 0
                                onTriggered: root.ops.moveNode(box.modelData.id, box.index - 1)
                            }
                            MenuItem {
                                text: "Move right"
                                enabled: box.index < root.nodes.length - 1
                                onTriggered: root.ops.moveNode(box.modelData.id, box.index + 1)
                            }
                            MenuItem { text: "Delete node"; onTriggered: root.deleteSelected() }
                        }
                    }
                }

                Text {
                    visible: !root.grade
                    x: 0; y: chain.topY + chain.boxH + 14
                    width: Math.max(300, chainView.width - 20)
                    text: "No grade on this clip yet. Press + to add a corrector node."
                    color: "#888888"
                    font.pixelSize: 11
                    wrapMode: Text.WordWrap
                }
            }
        }
    }
}
