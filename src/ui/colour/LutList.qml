import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import VideoEditor 1.0

// The Gallery's LUTs page: the project's LUTs (src/core/LutLibrary.h), made by
// the A button's AI modes or brought in. One is chosen by a click; it goes on
// a node of the node editor by dragging it there or with the Apply button (the
// selected node). The right button has the rest.
Item {
    id: root

    property var nodeEditor: null
    property string selectedId: ""
    property string editingId: ""
    readonly property var selected: Luts.luts.filter(function(l) { return l.id === selectedId })[0] || null
    signal said(string text)

    function browse() { importDialog.open() }
    function bringIn(path) {
        var r = Luts.importFile(path)
        if (!r.ok) { said(r.message); return }
        selectedId = r.id
        grid.positionViewAtEnd()
    }
    function apply(lut) {
        if (!nodeEditor || nodeEditor.clipId === "") { said("Select a clip first."); return false }
        if (lut.missing) { said("The LUT's file is missing."); return false }
        return nodeEditor.putLut(nodeEditor.selectedNodeId, lut.file)
    }
    // Does a clip or a still of the project (as it is now) name this file?
    function used(lut) {
        var p = JSON.parse(ApplicationWindow.window.getCompleteProjectJSON())
        delete p.luts
        return JSON.stringify(p).indexOf(lut.file) >= 0
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 6

        GridView {
            id: grid
            objectName: "lutGrid"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property int columns: Math.max(1, Math.floor(width / 130))
            cellWidth: Math.floor(width / columns)
            cellHeight: Math.round(cellWidth * 9 / 16) + 22
            model: Luts.luts
            ScrollBar.vertical: ScrollBar {}

            delegate: Item {
                id: cell
                required property var modelData
                objectName: "lut_" + modelData.id
                width: grid.cellWidth
                height: grid.cellHeight
                readonly property bool on: root.selectedId === modelData.id

                Rectangle {
                    x: 2; y: 2
                    width: parent.width - 4; height: parent.height - 22
                    color: "#101113"
                    border.width: cell.on ? 2 : 1
                    border.color: cell.on ? "#e8803a" : mouse.containsMouse ? "#6b7380" : "#383b40"
                    Image {
                        anchors.fill: parent
                        anchors.margins: 2
                        source: cell.modelData.missing ? "" : cell.modelData.picture
                        asynchronous: true
                        fillMode: Image.PreserveAspectFit
                    }
                    Text {
                        anchors.centerIn: parent
                        visible: cell.modelData.missing
                        text: "File missing"
                        color: "#e07060"
                        font.pixelSize: 11
                    }
                }
                Text {
                    x: 4
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 3
                    width: parent.width - 8
                    visible: root.editingId !== cell.modelData.id
                    text: cell.modelData.name
                    elide: Text.ElideMiddle
                    color: cell.on ? "white" : "#c8ccd0"
                    font.pixelSize: 11
                }
                MouseArea {
                    id: mouse
                    anchors.fill: parent
                    hoverEnabled: true
                    preventStealing: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    drag.smoothed: false        // the picture stays under the pointer
                    drag.target: pressedButtons & Qt.LeftButton && !cell.modelData.missing ? ghost : null
                    onPressed: function(m) {
                        root.selectedId = cell.modelData.id
                        ghost.lutFile = cell.modelData.file
                        ghost.picture = cell.modelData.picture
                        var p = mapToItem(ghost.parent, m.x, m.y)
                        ghost.x = p.x - ghost.width / 2; ghost.y = p.y - ghost.height / 2
                    }
                    onReleased: if (drag.active) ghost.Drag.drop()
                    onClicked: function(m) { if (m.button === Qt.RightButton) { menu.lut = cell.modelData; menu.popup() } }
                    Binding { target: ghost; property: "flying"; value: true; when: mouse.drag.active }
                    ToolTip.visible: containsMouse && !pressed && !menu.visible && root.editingId === ""
                    ToolTip.delay: 800
                    ToolTip.text: cell.modelData.name + (cell.modelData.credit ? "\n" + cell.modelData.credit : "") + "\n" + cell.modelData.file.split("/").pop()
                                  + "\nDrag it onto a node, or select a node and press Apply."
                }
                TextField {
                    objectName: "lutNameField"
                    anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: 2 }
                    height: 20
                    padding: 2
                    font.pixelSize: 11
                    visible: root.editingId === cell.modelData.id
                    onVisibleChanged: if (visible) { text = cell.modelData.name; forceActiveFocus(); selectAll() }
                    function finish(keep) {
                        if (root.editingId !== cell.modelData.id) return
                        root.editingId = ""
                        if (keep) Luts.rename(cell.modelData.id, text)
                    }
                    onAccepted: finish(true)
                    onActiveFocusChanged: if (!activeFocus) finish(true)
                    Keys.onEscapePressed: finish(false)
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: grid.count === 0
            text: "LUTs made by the A button's AI modes appear here. You can also bring in .cube files."
            wrapMode: Text.Wrap
            color: "#8a8f95"
            font.pixelSize: 11
        }
        Button {
            objectName: "applyLutButton"
            Layout.fillWidth: true
            implicitHeight: 24
            font.pixelSize: 11
            enabled: !!root.selected && !root.selected.missing && !!root.nodeEditor && root.nodeEditor.enabled && root.nodeEditor.clipId !== ""
            text: root.nodeEditor && root.nodeEditor.selectedNodeId === "" ? "Apply on a new node" : "Apply to the node"
            onClicked: root.apply(root.selected)
        }
    }

    // what is under the pointer while a LUT is dragged
    Item {
        id: ghost
        objectName: "lutGhost"
        parent: Overlay.overlay
        property bool flying: false
        property string lutFile: ""
        property string picture: ""
        width: 96; height: 54
        visible: flying
        opacity: 0.8
        Drag.active: flying
        Drag.keys: ["gcs-lut"]
        Drag.hotSpot: Qt.point(width / 2, height / 2)
        Image { anchors.fill: parent; source: ghost.picture; fillMode: Image.PreserveAspectFit }
        Rectangle { anchors.fill: parent; color: "transparent"; border.color: "#e8803a" }
    }

    Menu {
        id: menu
        objectName: "lutMenu"
        property var lut: ({})
        MenuItem { objectName: "lutApplyItem"; text: "Apply"; enabled: menu.lut.missing !== true; onTriggered: root.apply(menu.lut) }
        MenuItem { objectName: "lutExportItem"; text: "Export .cube..."; enabled: menu.lut.missing !== true
                   onTriggered: { exportDialog.lut = menu.lut; exportDialog.open() } }
        MenuSeparator {}
        MenuItem { objectName: "lutRenameItem"; text: "Rename"; onTriggered: root.editingId = menu.lut.id }
        MenuItem {
            objectName: "lutDeleteItem"
            text: "Delete..."
            onTriggered: {
                if (root.used(menu.lut)) { root.said("A clip or a still uses this LUT: take it off there first."); return }
                deleteDialog.lut = menu.lut
                deleteDialog.open()
            }
        }
    }

    FileDialog {
        id: importDialog
        title: "Bring in a 3D LUT"
        nameFilters: ["3D LUT (*.cube)", "All files (*)"]
        onAccepted: root.bringIn(decodeURIComponent(selectedFile.toString().replace("file://", "")))
    }
    FileDialog {
        id: exportDialog
        property var lut: ({})
        title: "Export the LUT"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "cube"
        nameFilters: ["3D LUT (*.cube)"]
        onAccepted: {
            var r = Luts.exportFile(lut.id, decodeURIComponent(selectedFile.toString().replace("file://", "")))
            root.said(r.ok ? "Exported." : r.message)
        }
    }

    Dialog {
        id: deleteDialog
        objectName: "lutDeleteDialog"
        property var lut: ({})
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: "Delete LUT"
        standardButtons: Dialog.Yes | Dialog.Cancel
        Label { text: "Delete the LUT \"" + (deleteDialog.lut.name || "") + "\"?\nThis cannot be undone." }
        onAccepted: Luts.remove(lut.id)
    }
}
