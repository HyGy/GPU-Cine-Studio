import QtQuick
import QtQuick.Controls

// The bottom strip of a timeline clip (Resolve style): link glyph, file name
// and right after it the clip length (ss:ff). No background of its own - it
// sits on the clip's blue (video) / green (audio) body.
Item {
    id: root
    property bool linked: false
    property bool hasText: false            // its file has a transcript
    property string textTip: ""             // shown over its mark
    property string label: ""
    property string lengthLabel: ""
    property color textColor: "white"
    property alias nameText: nameText
    property alias textMark: mark
    property alias lengthText: lenText
    property string nameObjectName: "clipNameText"
    property string lengthObjectName: "clipLengthText"

    clip: true

    // chain glyph (two rings; the font has no chain emoji)
    Item {
        id: glyph
        visible: root.linked
        x: 6; anchors.verticalCenter: parent.verticalCenter
        width: 16; height: 14
        Item {
            anchors.centerIn: parent
            width: 14; height: 9
            rotation: -40
            Rectangle { x: 0; y: 1; width: 8; height: 7; radius: 3.5; color: "transparent"; border.color: root.textColor; border.width: 1.5 }
            Rectangle { x: 6; y: 1; width: 8; height: 7; radius: 3.5; color: "transparent"; border.color: root.textColor; border.width: 1.5 }
        }
    }
    Row {
        anchors.left: glyph.visible ? glyph.right : parent.left
        anchors.leftMargin: glyph.visible ? 6 : 6
        anchors.verticalCenter: parent.verticalCenter
        spacing: 9
        Text {
            id: mark
            objectName: "clipHasTranscript"
            visible: root.hasText && root.width > 30
            text: "\u201ct\u201d"              // as in the Project Bin
            color: "#ffcf70"
            font.pixelSize: 12
            font.bold: true
            ToolTip.delay: 300
            ToolTip.text: root.textTip
            ToolTip.visible: ToolTip.text !== ""        // (a text that comes after it is not taken)
            readonly property string tipOpen: ToolTip.visible ? ToolTip.toolTip.text : ""      // what is really shown
        }
        Text {
            id: nameText
            objectName: root.nameObjectName
            text: root.label
            color: root.textColor
            font.pixelSize: 12
            elide: Text.ElideRight
            width: Math.min(implicitWidth, Math.max(0, root.width - (glyph.visible ? 28 : 6) - 6
                                                     - (mark.visible ? mark.implicitWidth + 9 : 0)
                                                     - (lenText.visible ? lenText.implicitWidth + 9 : 0)))
        }
        Text {
            id: lenText
            objectName: root.lengthObjectName
            text: root.lengthLabel
            color: root.textColor
            font.pixelSize: 12
            visible: root.width > 70 && text !== ""
        }
    }
}
