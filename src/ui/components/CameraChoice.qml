import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// The camera and lens a recording was made with, from the list of known ones (CameraList):
// those with the shape of its picture, found by typing.
Button {
    id: root
    property string camera: ""              // id, "" = not known
    property string model: ""               // what the file says, "" = nothing
    property bool byHand: false             // chosen here, not by the file
    property int pictureWidth: 0
    property int pictureHeight: 0
    signal picked(string id)
    readonly property var chosen: camera !== "" ? Cameras.camera(camera) : ({})
    implicitHeight: 24
    font.pixelSize: 11
    text: chosen.name ? chosen.name : model !== "" ? model + ": not in the list" : "Camera: not known"
    contentItem: Item {
        implicitWidth: 170
        Text { anchors { left: parent.left; right: arrow.left; rightMargin: 4; verticalCenter: parent.verticalCenter } text: root.text; color: root.enabled ? "white" : "#7c8188"; font: root.font; elide: Text.ElideRight }
        Text { id: arrow; anchors { right: parent.right; verticalCenter: parent.verticalCenter } text: "\u25be"; color: "#aeb3b9"; font.pixelSize: 11 }
    }
    ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500
    ToolTip.text: chosen.name ? chosen.name + "\n" + chosen.about + "\n" + (byHand ? "Chosen by you for this camera and picture size" : "Recognised from the file: " + model) : "The camera and lens of this recording: how wide it sees and how much it bends the edges"
    onClicked: popup.visible ? popup.close() : popup.open()

    Popup {
        id: popup
        objectName: "cameraPopup"
        y: root.height + 2
        width: 420; height: 320
        padding: 6
        margins: 8                          // stays inside the window
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        property var found: []
        function look() { found = Cameras.find(field.text, root.pictureWidth, root.pictureHeight) }
        onOpened: { look(); field.forceActiveFocus(); field.selectAll() }
        onClosed: found = []
        TextField {
            id: field
            objectName: "cameraSearch"
            width: parent.width; height: 26
            font.pixelSize: 12
            placeholderText: "Maker, camera, lens..."
            selectByMouse: true
            onTextChanged: if (popup.opened) wait.restart()
            Keys.onDownPressed: list.incrementCurrentIndex()
            Keys.onUpPressed: list.decrementCurrentIndex()
            onAccepted: { if (wait.running) { wait.stop(); popup.look() } if (popup.found[list.currentIndex]) list.pick(popup.found[list.currentIndex].id) }
            Timer { id: wait; interval: 120; onTriggered: popup.look() }
        }
        Text {
            id: count
            objectName: "cameraCount"
            anchors.top: field.bottom; anchors.topMargin: 4
            width: parent.width
            elide: Text.ElideRight
            text: popup.found.length === 0 ? "None of this picture shape (" + root.pictureWidth + "\u00d7" + root.pictureHeight + ") is known."
                                           : popup.found.length + " for this picture shape, the same size first"
            color: "#8a8f96"; font.pixelSize: 11
        }
        ListView {
            id: list
            objectName: "cameraFound"
            anchors { top: count.bottom; topMargin: 4; bottom: parent.bottom; left: parent.left; right: parent.right }
            clip: true
            model: popup.found
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            function pick(id) { popup.close(); root.picked(id) }
            header: ItemDelegate {
                objectName: "cameraNone"
                visible: root.byHand
                width: list.width; height: visible ? 26 : 0
                contentItem: Text { text: root.model !== "" ? "Automatic: " + root.model : "Not chosen"; color: "#dfe2e5"; font.pixelSize: 11; verticalAlignment: Text.AlignVCenter }
                onClicked: list.pick("")
            }
            delegate: ItemDelegate {
                id: row
                required property var modelData
                required property int index
                width: list.width; height: 38
                highlighted: ListView.isCurrentItem || modelData.id === root.camera
                contentItem: Column {
                    Text { width: parent.width; text: modelData.name; color: "white"; font.pixelSize: 12; elide: Text.ElideRight }
                    Text { width: parent.width; text: modelData.about; color: row.highlighted ? "white" : "#aeb3b9"; font.pixelSize: 10; elide: Text.ElideRight }
                }
                ToolTip.visible: hovered; ToolTip.delay: 700; ToolTip.text: modelData.name + "\n" + modelData.about
                onClicked: list.pick(modelData.id)
            }
        }
    }
}
