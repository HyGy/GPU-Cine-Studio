import QtQuick
import QtQuick.Window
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
    // Instead of mediaPath: function(seconds) -> {path, seconds, from} or null
    // (a timeline as a clip: the file seen there).
    property var pictureAt: null
    property real srcStart: 0          // source seconds at the clip's left edge
    property real durationSeconds: 0
    property real speed: 1             // source seconds in one second of the timeline
    property real pps: 100
    property var flick: null           // timeline Flickable (contentX / width)
    property real clipX: 0             // clip item x inside the flickable content
    property real aspect: 9 / 16       // canvas height / width
    property bool linked: false
    property string label: ""
    property bool showThumbs: true
    // Resolve layout: the thumbnails inset on the clip's blue body (thin black
    // frame around them), the name / length row below them on the same blue.
    // At twice the name row or less only the blue body and the name (Resolve).
    readonly property int barH: 24
    readonly property int inset: 3
    readonly property real stripH: Math.max(0, height - barH - 1)
    readonly property bool showPictures: height > 2 * barH
    readonly property int tileW: Math.max(16, Math.round((stripH - inset) / aspect))
    // Decode width of a tile: ONE size, the largest picture (112 px high) in
    // device pixels rounded up to 64 px; smaller tracks scale it down, so the
    // track height does not make new thumbnails. (Was a fixed 128 px: blurry.)
    readonly property int decodeW: Math.min(1024, Math.ceil(112 / aspect * Screen.devicePixelRatio / 64) * 64)
    // Tiles exist two tiles left of the view and one whole view width right of
    // it: playback's page-follow jumps one view to the right, and the pictures
    // there are already loaded (no blank strip filling in from the left).
    readonly property real viewL: flick ? flick.contentX - clipX - 2 * tileW : 0
    readonly property real viewR: flick ? flick.contentX + 2 * flick.width - clipX + tileW : width
    // Tile index range around the visible part; integer results, so the
    // dependents only change when a tile boundary is crossed.
    readonly property int firstTile: Math.max(0, Math.floor(viewL / tileW))
    readonly property int lastTile: Math.min(Math.ceil(width / tileW) - 1, Math.floor(viewR / tileW))
    readonly property int tileCount: showThumbs && showPictures && (mediaPath !== "" || pictureAt) && stripH >= 12 ? Math.max(0, lastTile - firstTile + 1) : 0
    // Delegates: a ring of a FIXED size (the widest possible tile range, from the
    // view width only), so scrolling never changes the ring and a delegate keeps
    // its tile while that tile stays in range.
    readonly property int ringSize: tileCount <= 0 ? 0
        : Math.min(Math.ceil(width / tileW), (flick ? Math.ceil((2 * flick.width + 3 * tileW) / tileW) + 2 : tileCount))
    // Source time step of a tile, a power-of-two multiple of 100 ms: tiles of
    // different zoom levels share cache entries.
    readonly property int stepMs: {
        var tileMs = tileW / Math.max(1e-6, pps) * 1000 * speed
        return 100 * Math.pow(2, Math.max(0, Math.floor(Math.log(Math.max(1, tileMs / 100)) / Math.LN2)))
    }
    property bool settled: true

    property string lengthLabel: ""
    property bool hasText: false
    property string textTip: ""
    property alias textMark: bar.textMark

    function tileUrl(i) {
        var t = srcStart + (i * tileW + Math.min(tileW, width - i * tileW) / 2) / Math.max(1e-6, pps) * speed
        t = Math.max(0, Math.min(t, srcStart + durationSeconds * speed - 0.04))
        var path = mediaPath, from = 0
        if (pictureAt) {
            var p = pictureAt(t)
            if (!p) return ""
            path = p.path; t = p.seconds; from = Math.ceil(p.from * 1000)
        }
        // floor: never past the clip/source end
        return path === "" ? "" : ClipThumbs.url(path, Math.max(from, Math.floor(t * 1000 / stepMs) * stepMs), decodeW)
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
        x: root.inset; y: root.inset; width: Math.max(0, parent.width - 2 * root.inset); height: Math.max(0, root.stripH - root.inset)
        clip: true
        Repeater {
            model: root.ringSize
            delegate: Image {
                id: tile
                required property int index
                // Ring layout: delegate i shows the tile with tileIdx = i (mod count), so a
                // scroll by k tiles re-targets only k delegates - the others keep their
                // tile, position and loaded picture.
                readonly property int tileIdx: root.firstTile + (((index - root.firstTile) % root.ringSize) + root.ringSize) % root.ringSize
                readonly property bool inRange: tileIdx <= root.lastTile
                visible: inRange
                readonly property string want: inRange ? root.tileUrl(tileIdx) : ""
                x: tileIdx * root.tileW
                y: 0
                width: root.tileW
                height: strip.height
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                cache: true
                smooth: true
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

    Rectangle {          // thin black frame around the pictures
        visible: strip.visible
        x: strip.x - 1; y: strip.y - 1; width: strip.width + 2; height: strip.height + 2
        color: "transparent"
        border.color: "#000000"
        border.width: 1
    }

    ClipLabelBar {
        id: bar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: root.barH
        linked: root.linked
        hasText: root.hasText
        textTip: root.textTip
        label: root.label
        lengthLabel: root.lengthLabel
    }
}
