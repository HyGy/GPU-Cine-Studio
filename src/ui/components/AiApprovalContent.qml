import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// Body of the AI connection-approval prompt (AiControl.askBeforeConnect):
// "AI client <name> wants to connect to this window - Deny / Allow". Shown
// by main.qml in an in-window non-modal Popup (above in-scene modal
// popups) and, while an application-modal dialog window blocks the main
// window, in a small tool window transient to that dialog. Buttons never
// take keyboard focus.
Column {
    id: content
    spacing: 8

    property alias allowButton: allowBtn
    property alias denyButton: denyBtn

    Text {
        text: "AI client \"" + AiControl.pendingClientName + "\" wants to connect to this window"
        color: "#e6eef5"
        font.pixelSize: 12
        font.bold: true
    }
    Text {      // its own words (tool "introduce")
        objectName: "aiApprovalPurpose"
        visible: AiControl.pendingPurpose !== ""
        width: Math.min(implicitWidth, 420)
        textFormat: Text.PlainText
        text: "It says: " + AiControl.pendingPurpose
        color: "#e6eef5"
        font.pixelSize: 12
        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
    }
    Text {
        text: "It could read and edit this project."
              + (AiControl.pendingCount > 1 ? "  (" + (AiControl.pendingCount - 1) + " more waiting)" : "")
        color: "#c0ccd8"
        font.pixelSize: 11
    }
    Row {
        anchors.right: parent.right
        spacing: 8
        Button {
            id: denyBtn
            text: "Deny"
            focusPolicy: Qt.NoFocus
            onClicked: AiControl.denyPending()
        }
        Button {
            id: allowBtn
            text: "Allow"
            focusPolicy: Qt.NoFocus
            onClicked: AiControl.allowPending()
        }
    }
}
