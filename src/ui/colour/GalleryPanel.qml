import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// The Colour tab's Gallery, left of the monitor: the project's stills
// (src/core/StillGallery.h). A click compares the still with the current
// picture (StillCompare.qml), a double click puts its grade on the selected
// clips (one undo step), the right button has the rest.
// Second page: the project's LUTs (LutList.qml).
Rectangle {
    id: root

    property var timelinePanel: null
    property var gradeOps: null
    property var takeInfo: null              // function() -> {clipName, timeline, timecode, grade}
    property string notice: ""
    property string editingId: ""            // the still whose name is being edited
    property var nodeEditor: null
    property string page: String(Backend.getSetting("colour/galleryPage", "stills")) === "luts" ? "luts" : "stills"
    function showPage(p) { page = p; Backend.setSetting("colour/galleryPage", p) }
    property alias lutList: lutList

    color: "#202326"
    clip: true

    function say(text) { notice = text; noticeTimer.restart() }
    Timer { id: noticeTimer; interval: 5000; onTriggered: root.notice = "" }
    Connections { target: Stills; function onFailed(message) { root.say(message) } }

    function take() {
        var r = Stills.take(takeInfo ? takeInfo() : ({}))
        if (!r.ok) say(r.message)
        else grid.positionViewAtEnd()
        return r
    }
    function apply(still) {
        var whole = gradeOps && gradeOps.wholeTimeline      // a still goes where the node editor is
        var ids = whole ? [gradeOps.clipId] : timelinePanel ? timelinePanel.selectedClipIds.filter(function(id) {
            var row = timelinePanel.findClipRowById(id)
            return row >= 0 && timelinePanel.clipsModel.get(row).hasVideo }) : []
        if (!still.hasGrade) { say("The clip had no grade when this still was taken."); return 0 }
        if (!ids.length) { say("Select a clip first."); return 0 }
        var n = timelinePanel.setClipsGrade(ids, Stills.grade(still.id), "Apply grade of still \"" + still.name + "\"")
        if (!n) say("The track of the clip is locked.")
        return n
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 6
        spacing: 6

        RowLayout {
            Layout.fillWidth: true
            spacing: 2
            Repeater {
                model: [["stills", "Stills"], ["luts", "LUTs"]]
                delegate: Rectangle {
                    required property var modelData
                    readonly property bool on: root.page === modelData[0]
                    objectName: "galleryPage_" + modelData[0]
                    implicitWidth: pageText.implicitWidth + 12; implicitHeight: 24; radius: 3
                    color: on ? "#3b3f45" : pageMouse.containsMouse ? "#2d3035" : "transparent"
                    Text { id: pageText; anchors.centerIn: parent; text: modelData[1]; color: parent.on ? "white" : "#aeb3b9"; font.pixelSize: 12; font.bold: parent.on }
                    MouseArea { id: pageMouse; anchors.fill: parent; hoverEnabled: true; onClicked: root.showPage(modelData[0]) }
                }
            }
            Item { Layout.fillWidth: true }
            Button {
                objectName: "takeStillButton"
                visible: root.page === "stills"
                text: "+ Still"
                implicitHeight: 24
                font.pixelSize: 11
                enabled: !!root.timelinePanel && root.timelinePanel.clipsModel.count > 0
                ToolTip.visible: hovered; ToolTip.delay: 600
                ToolTip.text: "Save the monitor's picture and the clip's grade"
                onClicked: root.take()
            }
            Button {
                objectName: "importLutButton"
                visible: root.page === "luts"
                text: "+ LUT"
                implicitHeight: 24
                font.pixelSize: 11
                ToolTip.visible: hovered; ToolTip.delay: 600
                ToolTip.text: "Bring in a .cube file"
                onClicked: lutList.browse()
            }
        }

        Text {
            objectName: "galleryNotice"
            Layout.fillWidth: true
            visible: text !== ""
            text: root.notice
            wrapMode: Text.Wrap
            color: "#f0c070"
            font.pixelSize: 11
        }

        GridView {
            id: grid
            objectName: "galleryGrid"
            visible: root.page === "stills"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property int columns: Math.max(1, Math.floor(width / 130))
            cellWidth: Math.floor(width / columns)
            cellHeight: Math.round(cellWidth * 9 / 16) + 22
            model: Stills.stills
            ScrollBar.vertical: ScrollBar {}

            delegate: Item {
                id: cell
                required property var modelData
                objectName: "still_" + modelData.id
                width: grid.cellWidth
                height: grid.cellHeight
                readonly property bool compared: Stills.compareId === modelData.id

                Rectangle {
                    id: frame
                    x: 2; y: 2
                    width: parent.width - 4; height: parent.height - 22
                    color: "#101113"
                    border.width: cell.compared ? 2 : 1
                    border.color: cell.compared ? "#e8803a" : mouse.containsMouse ? "#6b7380" : "#383b40"
                    Image {
                        anchors.fill: parent
                        anchors.margins: 2
                        visible: !cell.modelData.missing
                        source: cell.modelData.missing ? "" : "image://still/" + cell.modelData.id
                        sourceSize: Qt.size(320, 320)
                        fillMode: Image.PreserveAspectFit
                    }
                    Text {
                        anchors.centerIn: parent
                        visible: cell.modelData.missing
                        text: "File missing"
                        color: "#e07060"
                        font.pixelSize: 11
                    }
                    Rectangle {
                        objectName: "stillGradeMark"
                        visible: cell.modelData.hasGrade
                        anchors { right: parent.right; top: parent.top; margins: 4 }
                        width: 14; height: 14; radius: 2
                        color: "#e8a33a"
                        Text { anchors.centerIn: parent; text: "G"; color: "#202326"; font.pixelSize: 10; font.bold: true }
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
                    color: cell.compared ? "white" : "#c8ccd0"
                    font.pixelSize: 11
                }
                MouseArea {
                    id: mouse
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    property string before: ""
                    onClicked: function(m) {
                        if (m.button === Qt.RightButton) { menu.still = cell.modelData; menu.popup(); return }
                        before = Stills.compareId
                        Stills.compareId = cell.compared || cell.modelData.missing ? "" : cell.modelData.id
                    }
                    // its first click already switched the comparison: back to what it was
                    onDoubleClicked: function(m) {
                        if (m.button !== Qt.LeftButton) return
                        Stills.compareId = before
                        root.apply(cell.modelData)
                    }
                    ToolTip.visible: containsMouse && !menu.visible && root.editingId === ""
                    ToolTip.delay: 800
                    ToolTip.text: cell.modelData.name + "\n" + cell.modelData.timeline + "  " + cell.modelData.timecode
                                  + "\nClick: compare.  Double click: apply its grade."
                }
                TextField {
                    objectName: "stillNameField"
                    anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: 2 }
                    height: 20
                    padding: 2
                    font.pixelSize: 11
                    visible: root.editingId === cell.modelData.id
                    onVisibleChanged: if (visible) { text = cell.modelData.name; forceActiveFocus(); selectAll() }
                    function finish(keep) {
                        if (root.editingId !== cell.modelData.id) return
                        root.editingId = ""
                        if (keep) Stills.rename(cell.modelData.id, text)
                    }
                    onAccepted: finish(true)
                    onActiveFocusChanged: if (!activeFocus) finish(true)
                    Keys.onEscapePressed: finish(false)
                }
            }
        }

        LutList {
            id: lutList
            objectName: "lutList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.page === "luts"
            nodeEditor: root.nodeEditor
            onSaid: function(text) { root.say(text) }
        }

        Text {
            Layout.fillWidth: true
            visible: root.page === "stills" && grid.count === 0
            text: "Save a still of a shot you like, then compare other shots with it."
            wrapMode: Text.Wrap
            color: "#8a8f95"
            font.pixelSize: 11
        }
    }

    Menu {
        id: menu
        objectName: "stillMenu"
        property var still: ({})
        MenuItem {
            objectName: "stillApplyItem"
            text: "Apply Grade"
            enabled: menu.still.hasGrade === true
            onTriggered: root.apply(menu.still)
        }
        MenuItem {
            objectName: "stillCompareItem"
            text: Stills.compareId === menu.still.id ? "Stop Comparing" : "Compare"
            enabled: menu.still.missing !== true
            onTriggered: Stills.compareId = Stills.compareId === menu.still.id ? "" : menu.still.id
        }
        MenuItem {
            objectName: "stillWipeItem"
            text: Stills.vertical ? "Split Top / Bottom" : "Split Left / Right"
            onTriggered: Stills.vertical = !Stills.vertical
        }
        MenuSeparator {}
        MenuItem {
            objectName: "stillRenameItem"
            text: "Rename"
            onTriggered: root.editingId = menu.still.id
        }
        MenuItem {
            objectName: "stillDeleteItem"
            text: "Delete..."
            onTriggered: { deleteDialog.still = menu.still; deleteDialog.open() }
        }
    }

    Dialog {
        id: deleteDialog
        objectName: "stillDeleteDialog"
        property var still: ({})
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: "Delete Still"
        standardButtons: Dialog.Yes | Dialog.Cancel
        Label { text: "Delete the still \"" + (deleteDialog.still.name || "") + "\"?\nThis cannot be undone." }
        onAccepted: Stills.remove(still.id)
    }
}
