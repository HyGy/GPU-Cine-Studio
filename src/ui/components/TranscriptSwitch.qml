import QtQuick
import QtQuick.Controls

// The Transcript tab's switch for TranscriptOverlay.qml, in the tabs' row.
CheckBox {
    id: root
    property var store: null
    objectName: "transcriptOnMonitors"
    padding: 0
    implicitHeight: 18
    focusPolicy: Qt.NoFocus
    text: "Show on Monitors"
    font.pixelSize: 11
    checked: !!store && store.onMonitors
    onToggled: store.setOnMonitors(checked)
    indicator.width: 14
    indicator.height: 14
    contentItem: Text {
        leftPadding: root.indicator.width + 5
        text: root.text; font: root.font; color: "#c8ccd0"
        verticalAlignment: Text.AlignVCenter
    }
    ToolTip.visible: hovered; ToolTip.delay: 500
    ToolTip.text: "The text over the picture of the Clip Monitor and the Project Monitor.\nOnly to read along: it is not rendered. Its look: Settings > Transcript"
}
