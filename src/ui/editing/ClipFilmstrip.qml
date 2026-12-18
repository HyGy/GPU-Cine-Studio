import QtQuick
import VideoEditor 1.0

// Video clip body on the timeline (Resolve style): filmstrip of thumbnails on
// top, a narrow bar below with the link glyph (clip linked with audio), the
// file name and the clip length as ss:ff (m:ss:ff, h:mm:ss:ff).
//
// Cheap by construction: only the tiles in (or one tile around) the visible
// part of the clip exist, tile sources are the quantised clipthumb URLs (disk
// cache friendly), and while the pixels-per-second / visible range is still
// changing (zoom, scroll, trim) no new request is made - they are issued after
// a short settle, and QML cancels requests of tiles that went away meanwhile.
Item {
    id: root

    property string mediaPath: ""      // proxy if installed, else the source
    property real srcStart: 0          // source seconds at the clip's left edge
    property real durationSeconds: 0
    property real pps: 100
    property var flick: null           // timeline Flickable (contentX / width)
    property real clipX: 0             // clip item x inside the flickable content
    property real aspect: 9 / 16       // canvas height / width
    property bool linked: false
    property string label: ""
    property bool showThumbs: true
    readonly property int barH: 14
    readonly property real stripH: Math.max(0, height - barH)
    readonly property int tileW: Math.max(16, Math.round(stripH / aspect))
    readonly property real viewL: flick ? flick.contentX - clipX - tileW : 0
    readonly property real viewR: flick ? flick.contentX + flick.width - clipX + tileW : width
    // Tile index range around the visible part; integer results, so the
    // dependents only change when a tile boundary is crossed.
    readonly property int firstTile: Math.max(0, Math.floor(viewL / tileW))
    readonly property int lastTile: Math.min(Math.ceil(width / tileW) - 1, Math.floor(viewR / tileW))
    readonly property int tileCount: showThumbs && mediaPath !== "" && stripH >= 12 ? Math.max(0, lastTile - firstTile + 1) : 0
    // Source time step of a tile, a power-of-two multiple of 100 ms: tiles of
    // different zoom levels share cache entries.
    readonly property int stepMs: {
        var tileMs = tileW / Math.max(1e-6, pps) * 1000
        return 100 * Math.pow(2, Math.max(0, Math.floor(Math.log(Math.max(1, tileMs / 100)) / Math.LN2)))
    }
    property bool settled: true

    property string lengthLabel: ""

    function tileMs(i) {
        var t = srcStart + (i * tileW + Math.min(tileW, width - i * tileW) / 2) / Math.max(1e-6, pps)
        t = Math.min(t, srcStart + durationSeconds - 0.04)
        var ms = Math.max(0, t * 1000)
        return Math.floor(ms / stepMs) * stepMs   // floor: never past the clip/source end
    }

    // Anything that re-lays the strip out holds the new requests back briefly.
    onPpsChanged: hold()
    onFirstTileChanged: hold()
    onLastTileChanged: hold()
    onSrcStartChanged: hold()
    onWidthChanged: hold()
    onMediaPathChanged: hold()
    function hold() { settled = false; settleTimer.restart() }
    Timer { id: settleTimer; interval: 120; onTriggered: root.settled = true }

    clip: true

    Item {
        id: strip
        visible: root.tileCount > 0
        x: 0; y: 0; width: parent.width; height: root.stripH
        Repeater {
            model: root.tileCount
            delegate: Image {
                id: tile
                required property int index
                readonly property int tileIdx: root.firstTile + index
                readonly property string want: root.mediaPath === "" ? ""
                    : ClipThumbs.url(root.mediaPath, root.tileMs(tileIdx), 128)
                x: tileIdx * root.tileW
                y: 0
                width: root.tileW
                height: root.stripH
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                cache: true
                smooth: false
                // Holds the previous picture until the layout settled.
                onWantChanged: if (root.settled) source = want
                Component.onCompleted: if (root.settled) source = want
                Connections {
                    target: root
                    function onSettledChanged() { if (root.settled) tile.source = tile.want }
                }
                Rectangle {   // thin seam between frames
                    anchors.right: parent.right
                    width: 1; height: parent.height
                    color: "#30000000"
                }
            }
        }
    }

    Rectangle {
        id: bar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: root.barH
        color: "#c82a6fbf"

        // chain glyph (two rings; the font has no chain emoji)
        Item {
            id: glyph
            visible: root.linked
            x: 3; anchors.verticalCenter: parent.verticalCenter
            width: 12; height: 10
            Item {
                anchors.centerIn: parent
                width: 10; height: 7
                rotation: -40
                Rectangle { x: 0; y: 1; width: 6; height: 5; radius: 2.5; color: "transparent"; border.color: "white"; border.width: 1 }
                Rectangle { x: 4; y: 1; width: 6; height: 5; radius: 2.5; color: "transparent"; border.color: "white"; border.width: 1 }
            }
        }
        Text {
            id: lenText
            objectName: "clipLengthText"
            anchors.right: parent.right
            anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            text: root.lengthLabel
            color: "#e8f1ff"
            font.pixelSize: 9
            visible: root.width > 60
        }
        Text {
            objectName: "clipNameText"
            anchors.left: glyph.visible ? glyph.right : parent.left
            anchors.leftMargin: glyph.visible ? 1 : 4
            anchors.right: lenText.visible ? lenText.left : parent.right
            anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            text: root.label
            color: "white"
            font.pixelSize: 10
            elide: Text.ElideRight
        }
    }
}
