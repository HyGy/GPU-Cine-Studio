import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// Over every page of the main window, until it is answered: the tracking of an object (or
// its fine edges) broke off, e.g. because the video memory was full.
Popup {
    id: root
    objectName: "maskWarning"
    property var mask: null             // MaskTask
    property var media: null            // function(clipId): WindowTrackTask.media()
    readonly property var w: mask ? mask.warning : null
    property string refused: ""         // why it cannot go on now

    // the other GPUs of the computer: they have memory of their own
    readonly property var others: {
        var m = !w ? null : w.edges ? mask.edgeModel : mask.model
        return m ? (AiModels.devices, AiModels.otherGpus(m.modelId)) : []
    }
    function goOn(gpu) { refused = mask.goOn(w, media(w.clip), gpu) }
    onWChanged: refused = ""

    parent: Overlay.overlay
    visible: w !== null
    modal: false; dim: false; focus: false
    closePolicy: Popup.NoAutoClose
    z: 99000
    x: parent ? Math.round((parent.width - width) / 2) : 0
    y: 44
    padding: 12
    enter: Transition {}
    exit: Transition {}
    background: Rectangle { radius: 4; color: "#4a2f2a"; border.color: "#ff8a5c"; border.width: 1 }
    contentItem: Column {
        spacing: 8
        Text {
            objectName: "maskWarningTitle"
            text: !root.w ? "" : root.w.edges ? "The fine edges of the object mask are not finished" : "Tracking the object did not succeed: it stopped before the end"
            color: "white"; font.pixelSize: 13; font.bold: true
        }
        Text {
            objectName: "maskWarningText"
            width: Math.max(460, buttons.implicitWidth)
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
            text: !root.w ? "" : root.w.text + (root.others.length ? "\nThis computer has another graphics card too: it can go on there, for this time only. That may be slower." : "") + (root.refused ? "\n" + root.refused : "")
            color: "#f0ddd6"; font.pixelSize: 12
        }
        Row {
            id: buttons
            anchors.right: parent.right
            spacing: 8
            Button { objectName: "maskWarningClose"; text: "Close"; focusPolicy: Qt.NoFocus; onClicked: root.mask.warning = null }
            Button {
                objectName: "maskWarningGoOn"; text: "Go on from there"; focusPolicy: Qt.NoFocus
                enabled: !!root.mask && !root.mask.tracking && !root.mask.refining
                onClicked: root.goOn("")
            }
            Repeater {
                model: root.others
                Button {
                    required property var modelData
                    objectName: "maskWarningOther"
                    text: "Go on with " + modelData.name; focusPolicy: Qt.NoFocus
                    enabled: !!root.mask && !root.mask.tracking && !root.mask.refining
                    onClicked: root.goOn(modelData.id)
                }
            }
        }
    }
}
