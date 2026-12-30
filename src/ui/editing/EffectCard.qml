import QtQuick
import QtQuick.Controls

// One effect in the Effects panel: its picture and name, a star, "+", and the source of the
// drag onto a clip. A plain click does nothing, on purpose: an effect is only added by "+" or
// by a drag, never by a stray click.
Item {
    id: card

    property var preset: null
    property var panel: null            // the EffectBrowserPanel

    readonly property bool hasTarget: !!panel.timelinePanel
        && panel.timelinePanel.hasCompatibleTarget(panel.targetClipIds(), preset.mediaType)
    readonly property bool favourite: panel.isFavourite(preset.type)
    readonly property bool hovered: itemArea.containsMouse || starArea.containsMouse || plusArea.containsMouse
    // the pointer on the card, 0 (left edge) .. 1 (right edge); -1 = it is not there
    readonly property real scrub: itemArea.containsMouse && !itemArea.dragActive
        ? Math.max(0, Math.min(1, itemArea.mouseX / width)) : -1

    objectName: "effectCard_" + preset.type
    height: picture.height + 32

    property bool told: false           // effectHovered was sent, effectHoverLeft not yet
    function tellLeft() { if (told) { told = false; panel.effectHoverLeft() } }
    onScrubChanged: {
        if (scrub < 0) { tellLeft(); return }
        told = true
        panel.effectHovered(preset, scrub)
    }
    Component.onDestruction: tellLeft()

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

    Rectangle {
        anchors.fill: parent
        radius: 3
        color: card.hovered ? "#4a4f55" : "transparent"
    }

    Item {
        anchors.fill: parent
        opacity: card.hasTarget ? 1.0 : 0.5

        Image {
            id: picture
            x: 2; y: 2
            width: parent.width - 4
            height: Math.round(width * 9 / 16)
            objectName: "effectPicture_" + card.preset.type
            source: "qrc:/images/effects/" + card.preset.type + ".png"
            smooth: true
            mipmap: true
        }

        Text {
            id: nameText
            anchors.top: picture.bottom
            anchors.topMargin: 1
            anchors.left: picture.left
            anchors.right: picture.right
            text: card.preset.name
            color: "white"
            font.pixelSize: 11
            lineHeight: 0.9
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
        }
    }

    Rectangle {
        objectName: "effectLine_" + card.preset.type
        visible: card.scrub >= 0
        x: Math.max(picture.x, Math.min(picture.x + picture.width - 1, Math.round(card.scrub * card.width)))
        y: picture.y
        width: 1
        height: picture.height
        color: "white"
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

        ToolTip.visible: containsMouse && !pressed && nameText.truncated
        ToolTip.text: card.preset.name
        ToolTip.delay: 600
    }

    Rectangle {
        x: card.width - 23; y: 5
        width: 18; height: 18
        radius: 3
        color: starArea.containsMouse ? "#5a9eff" : "#a0202020"
        visible: card.favourite || card.hovered

        Text {
            anchors.centerIn: parent
            text: card.favourite ? "★" : "☆"
            color: card.favourite ? "#ffd24a" : "white"
            font.pixelSize: 13
        }
        MouseArea {
            id: starArea
            objectName: "effectStar_" + card.preset.type
            anchors.fill: parent
            hoverEnabled: true
            onClicked: card.panel.toggleFavourite(card.preset.type)
        }
        ToolTip.visible: starArea.containsMouse
        ToolTip.text: card.favourite ? "Remove from Favourites" : "Add to Favourites"
        ToolTip.delay: 400
    }

    Rectangle {
        x: card.width - 23; y: picture.height - 19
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
