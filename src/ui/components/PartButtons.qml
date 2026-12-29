import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// Previous / next In and "play In to Out" of a clip monitor (ClipParts.qml).
Row {
    id: root
    property var parts: null
    property string shortcutId: ""         // where it works
    property bool steps: true               // room for the two arrows
    spacing: 2
    component Tool: Button {
        property string tip: ""
        width: 30; height: 30; padding: 4
        anchors.verticalCenter: parent ? parent.verticalCenter : undefined
        icon.color: enabled ? "#eff0f1" : "#6d6f73"
        icon.width: 18; icon.height: 18
        display: AbstractButton.IconOnly
        focusPolicy: Qt.NoFocus
        Accessible.name: tip
        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: tip
    }
    Tool {
        objectName: "prevInButton"; visible: root.steps
        icon.source: "qrc:/icons/prev-in.svg"
        tip: "Previous In (the marked one or a used part)"
        enabled: !!root.parts && root.parts.starts.length > 0
        onClicked: root.parts.step(-1)
    }
    Tool {
        objectName: "playInOutButton"
        icon.source: "qrc:/icons/play-in-out.svg"
        tip: "Play from In to Out" + (root.parts && !root.parts.marked ? " (the part used on the timeline)" : "")
             + (root.shortcutId !== "" && Backend.shortcuts.revision >= 0 && Backend.shortcuts.displayText(root.shortcutId) ? " (" + Backend.shortcuts.displayText(root.shortcutId) + ")" : "")
        enabled: !!root.parts && root.parts.any && !!root.parts.player && root.parts.player.currentFile !== ""
        onClicked: root.parts.play()
    }
    Tool {
        objectName: "nextInButton"; visible: root.steps
        icon.source: "qrc:/icons/next-in.svg"
        tip: "Next In (the marked one or a used part)"
        enabled: !!root.parts && root.parts.starts.length > 0
        onClicked: root.parts.step(1)
    }
}
