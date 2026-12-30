import QtQuick
import QtQuick.Controls
import "../components"

// One effect in the Effects panel: its picture, "+", and the source of the drag onto a clip.
// A plain click does nothing, on purpose: an effect is only added by "+" or by a drag, never
// by a stray click.
BrowserCard {
    id: card

    property var preset: null
    property var panel: null            // the EffectBrowserPanel

    readonly property bool hasTarget: !!panel.timelinePanel
        && panel.timelinePanel.hasCompatibleTarget(panel.targetClipIds(), preset.mediaType)

    type: preset.type
    name: preset.name
    dimmed: !hasTarget
    pointed: itemArea.containsMouse || plusArea.containsMouse
    picture: Image {
        objectName: "effectPicture_" + card.preset.type
        anchors.fill: parent
        source: "qrc:/images/effects/" + card.preset.type + ".png"
        mipmap: true
    }

    // The proxy lives in workspaceRoot, so the list's clip does not cut it off (as in ProjectBinPanel.qml).
    Item {
        id: dragProxy
        parent: card.panel.workspaceRoot
        visible: itemArea.dragActive
        width: 160; height: 28
        z: 10000

        Drag.active: itemArea.dragActive
        Drag.dragType: Drag.Internal
        Drag.supportedActions: Qt.CopyAction
        // TimelineClip.qml's DropArea: applied to THAT clip
        Drag.keys: ["effect-preset"]
        Drag.hotSpot.x: 12
        Drag.hotSpot.y: height / 2
        // The presets are plain JSON-safe literals: the drop side only needs JSON.parse().
        Drag.mimeData: ({
            "text/plain": card.preset.name,
            "application/x-effect-preset": JSON.stringify(card.preset)
        })

        Rectangle {
            anchors.fill: parent
            color: "#5a9eff"
            opacity: 0.85
            radius: 4
            Text {
                anchors.centerIn: parent
                text: "+ " + card.preset.name
                color: "white"
                font.pixelSize: 11
                elide: Text.ElideRight
                width: parent.width - 8
            }
        }
    }

    MouseArea {
        id: itemArea
        anchors.fill: parent
        hoverEnabled: true
        // Without this the list would take over the drag to the timeline.
        preventStealing: true

        property bool dragActive: false
        property point dragStartPos

        function moveProxy(mouse) {
            var g = mapToItem(card.panel.workspaceRoot, mouse.x, mouse.y)
            dragProxy.x = g.x - dragProxy.Drag.hotSpot.x
            dragProxy.y = g.y - dragProxy.Drag.hotSpot.y
        }

        onPressed: function(mouse) {
            dragStartPos = Qt.point(mouse.x, mouse.y)
            dragActive = false
            if (card.panel.workspaceRoot) moveProxy(mouse)
        }
        onPositionChanged: function(mouse) {
            if (!pressed || !card.panel.workspaceRoot) return
            moveProxy(mouse)
            if (!dragActive) {
                var dx = mouse.x - dragStartPos.x, dy = mouse.y - dragStartPos.y
                if (Math.sqrt(dx * dx + dy * dy) > 5) {
                    dragActive = true
                    dragProxy.Drag.start()
                }
            }
        }
        onReleased: {
            if (dragActive) dragProxy.Drag.drop()
            dragActive = false
        }
        onCanceled: dragActive = false
    }

    Rectangle {
        x: card.width - 23; y: card.pictureBottom - 21
        width: 18; height: 18
        radius: 3
        color: plusArea.containsMouse && card.hasTarget ? "#5a9eff" : "#a0202020"
        opacity: card.hasTarget ? 1.0 : 0.5
        visible: card.hovered

        Text {
            anchors.centerIn: parent
            text: "+"
            color: "white"
            font.pixelSize: 14
            font.bold: true
        }
        MouseArea {
            id: plusArea
            objectName: "effectAdd_" + card.preset.type
            anchors.fill: parent
            hoverEnabled: true
            enabled: card.hasTarget
            onClicked: card.panel.applyPreset(card.preset)
        }
        ToolTip.visible: plusArea.containsMouse
        ToolTip.text: "Add to selected clip(s)"
        ToolTip.delay: 400
    }
}
