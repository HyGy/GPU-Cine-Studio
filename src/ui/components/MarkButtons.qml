import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// In, Out, clear, and "keep this part" under Logging's picture.
Row {
    id: root
    property var parts: null                // ClipParts
    property bool usable: false
    signal picked(string id)                // a shortcut's id
    signal keepRequested()
    spacing: 2
    component Tool: Button {
        property string tip: ""
        property string shortcutId: ""
        width: 30; height: 30; padding: 4
        icon.color: enabled ? "#eff0f1" : "#6d6f73"
        icon.width: 18; icon.height: 18
        display: AbstractButton.IconOnly
        focusPolicy: Qt.NoFocus
        Accessible.name: tip
        ToolTip.visible: hovered; ToolTip.delay: 500
        ToolTip.text: tip + (shortcutId !== "" && Backend.shortcuts.revision >= 0 && Backend.shortcuts.displayText(shortcutId) ? " (" + Backend.shortcuts.displayText(shortcutId) + ")" : "")
    }
    Tool {
        objectName: "loggingMarkIn"; shortcutId: "mark_in"
        icon.source: "qrc:/icons/mark-in.svg"
        tip: "Mark In: the part starts at this frame"
        enabled: root.usable
        onClicked: root.picked(shortcutId)
    }
    Tool {
        objectName: "loggingMarkOut"; shortcutId: "mark_out"
        icon.source: "qrc:/icons/mark-out.svg"
        tip: "Mark Out: this frame is the last one of the part"
        enabled: root.usable
        onClicked: root.picked(shortcutId)
    }
    Tool {
        objectName: "loggingClearMarks"; shortcutId: "clear_in_out"
        icon.source: "qrc:/icons/mark-clear.svg"
        tip: "Clear In and Out"
        enabled: root.usable && !!root.parts && root.parts.marked
        onClicked: root.picked(shortcutId)
    }
    Tool {
        objectName: "loggingKeepPart"
        icon.source: "qrc:/icons/keep-part.svg"
        tip: "Make a virtual clip from In to Out (Project Bin > Virtual, under the file's name)"
        enabled: root.usable && !!root.parts && root.parts.marked
        onClicked: root.keepRequested()
    }
}
