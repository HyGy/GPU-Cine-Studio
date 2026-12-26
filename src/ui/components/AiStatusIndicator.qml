import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// AI control indicator + pause button (top bar, next to the GPU load
// readout). Shows this window's MCP state from AiControl: "AI off" (only
// when AI control is enabled in Settings; hidden entirely otherwise),
// "AI" (listening, no client), "AI · n" (n connected clients), and the
// pause state in amber ("AI paused"). The button pauses / resumes AI
// control (AiControl.togglePaused(); shortcut action "ai_pause"). Never
// takes keyboard focus, no popups, no continuous animation.
Row {
    id: ind
    signal clicked()   // on the pill: Settings > AI, where the connections are listed
    objectName: "aiStatusIndicator"
    spacing: 4
    // User rule (2026-12-11): with AI control disabled in Settings (the
    // "new windows" default, ai/enableForNewWindows) and this window's
    // server off, nothing is shown at all; the dimmed "AI off" pill only
    // appears when AI control is enabled in Settings but off here.
    readonly property bool hiddenBySettings: off && !AiControl.enableForNewWindows
    visible: !hiddenBySettings

    readonly property bool off: AiControl.state === "off"
    readonly property bool paused: AiControl.paused
    readonly property int clients: AiControl.clientCount
    readonly property string shortcutText: {
        var _ = Backend.shortcuts.revision
        return Backend.shortcuts.displayText("ai_pause")
    }
    readonly property string label: {
        if (paused) return clients > 0 ? "AI paused · " + clients : "AI paused"
        if (off) return "AI off"
        if (AiControl.state === "error") return "AI error"
        return clients > 0 ? "AI · " + clients : "AI"
    }

    Rectangle {
        id: pill
        objectName: "aiStatusPill"
        anchors.verticalCenter: parent.verticalCenter
        height: 22
        width: pillText.implicitWidth + 18
        radius: 11
        color: ind.paused ? "#d08a20"
             : ind.off ? "transparent"
             : AiControl.state === "error" ? "#7a2e2e"
             : ind.clients > 0 ? "#2f5d3a" : "#3a3f44"
        border.width: 1
        border.color: ind.paused ? "#f0b040" : (ind.clients > 0 ? "#4f8a5c" : "#5a6066")
        opacity: ind.off && !ind.paused ? 0.6 : 1.0

        Accessible.role: Accessible.Button
        Accessible.name: ind.label

        Text {
            id: pillText
            anchors.centerIn: parent
            text: ind.label
            color: ind.paused ? "#1c1c1c" : "#e6eef5"
            font.pixelSize: 11
            font.bold: ind.paused || ind.clients > 0
        }

        MouseArea {
            id: pillMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: ind.clicked()
        }
        ToolTip.visible: pillMouse.containsMouse
        ToolTip.delay: 400
        ToolTip.text: (ind.paused ? "AI control is PAUSED by you: AI clients get a 'paused' error until you resume.\n" : "")
                      + AiControl.statusText + "\nClick: the connections, in Settings > AI"
    }

    Button {
        id: pauseButton
        objectName: "aiPauseButton"
        anchors.verticalCenter: parent.verticalCenter
        width: 26
        height: 22
        flat: true
        focusPolicy: Qt.NoFocus
        Accessible.name: ind.paused ? "Resume AI control" : "Pause AI control"
        onClicked: AiControl.togglePaused()

        contentItem: Item {
            // Pause: two bars. Resume: a play triangle.
            Row {
                anchors.centerIn: parent
                spacing: 3
                visible: !ind.paused
                Rectangle { width: 3; height: 10; color: "#e6eef5" }
                Rectangle { width: 3; height: 10; color: "#e6eef5" }
            }
            Canvas {
                id: playIcon
                anchors.centerIn: parent
                width: 10
                height: 11
                visible: ind.paused
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.reset()
                    ctx.fillStyle = "#f0b040"
                    ctx.beginPath()
                    ctx.moveTo(0, 0)
                    ctx.lineTo(width, height / 2)
                    ctx.lineTo(0, height)
                    ctx.closePath()
                    ctx.fill()
                }
                onVisibleChanged: requestPaint()
            }
        }
        background: Rectangle {
            radius: 3
            color: pauseButton.down ? "#555b61" : (pauseButton.hovered ? "#474c52" : "transparent")
            border.width: ind.paused ? 1 : 0
            border.color: "#f0b040"
        }
        ToolTip.visible: hovered
        ToolTip.delay: 400
        ToolTip.text: (ind.paused ? "Resume AI control" : "Pause AI control")
                      + (ind.shortcutText !== "" ? " (" + ind.shortcutText + ")" : "")
    }
}
