import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// One scope: a kind selector above the picture (image://scope/<kind>/<rev>
// from ScopeEngine) and a graticule drawn here, resolution independent.
Item {
    id: root

    // "parade" | "waveform" | "vectorscope" | "histogram" | "cie" (Resolve's order)
    property string kind: "parade"
    readonly property var kinds: ["parade", "waveform", "vectorscope", "histogram", "cie"]
    readonly property var kindNames: ["Parade", "Waveform", "Vectorscope", "Histogram", "CIE Chromaticity"]
    // vectorscope options (the scope panel's "..." menu)
    property bool skinTone: false          // skin tone indicator line
    property int targets: 75               // colour-bar target boxes at 75% or 100%
    // parade menu: graticule brightness 0..1 (0.5 = default; 0 also hides the numbers), reference level lines (10-bit)
    property real gratLevel: 0.5
    property bool showRef: false
    property int refLow: 0
    property int refHigh: 1023
    readonly property real gratAlpha: Math.min(2, gratLevel * 2)

    Rectangle {
        id: frame
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        color: "#0a0c0e"
        border.color: "#2a2d31"
        clip: true

        // the drawing area: square for the vectorscope, the full frame otherwise
        Item {
            id: plot
            readonly property bool square: root.kind === "vectorscope" || root.kind === "cie"
            readonly property real m: 58              // room for the labels on the left
            readonly property real topM: root.kind === "histogram" ? 24 : 14   // histogram labels run along the top
            readonly property color gold: "#a8892f"
            readonly property color goldDim: Qt.rgba(0.66, 0.54, 0.18, 0.5)
            x: square ? m + Math.max(0, (parent.width - m - Math.min(parent.width - m, parent.height - 8)) / 2) : m
            y: square ? 4 : topM
            width: square ? Math.min(parent.width - m - 14, parent.height - 8) : parent.width - m - 14
            height: square ? width : parent.height - topM - 14 - (root.kind === "parade" || root.kind === "waveform" ? 12 : 0)
            // the engine renders the images at the on-screen pixel size
            function reportSize() {
                if (width > 8 && height > 8) {
                    var d = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
                    Scopes.setViewSize(Math.round(width * d), Math.round(height * d))
                }
            }
            onWidthChanged: reportSize()
            onHeightChanged: reportSize()
            Component.onCompleted: reportSize()

            Image {
                id: img
                objectName: "scopeImage"
                anchors.fill: parent
                visible: root.kind !== "histogram"
                fillMode: Image.Stretch
                cache: false
                smooth: true
                mipmap: true
                source: "image://scope/" + root.kind + "/" + Scopes.revision
            }
            // histogram: three stacked lanes R, G, B, each a 1 px line over a translucent fill (vector)
            Canvas {
                id: histCanvas
                objectName: "scopeHistogram"
                anchors.fill: parent
                visible: root.kind === "histogram"
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()
                Connections {
                    target: Scopes
                    function onRevisionChanged() { if (root.kind === "histogram") histCanvas.requestPaint() }
                }
                Connections { target: root; function onKindChanged() { histCanvas.requestPaint() } }
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.reset()
                    if (root.kind !== "histogram") return
                    var d = Scopes.histogramData()
                    if (!d || d.length < 768) return
                    var w = width, h = height, lh = h / 3
                    var cols = [[224, 64, 64], [32, 192, 32], [40, 130, 230]]
                    for (var c = 0; c < 3; c++) {
                        var base = (c + 1) * lh - 1.5, amp = lh * 0.92
                        ctx.beginPath()
                        ctx.moveTo(0, base)
                        for (var i = 0; i < 256; i++) ctx.lineTo(i / 255 * (w - 1), base - d[c * 256 + i] * amp)
                        ctx.lineTo(w - 1, base)
                        ctx.closePath()
                        ctx.fillStyle = "rgba(" + cols[c][0] + "," + cols[c][1] + "," + cols[c][2] + ",0.28)"
                        ctx.fill()
                        ctx.beginPath()
                        for (var j = 0; j < 256; j++) {
                            var x = j / 255 * (w - 1), y = base - d[c * 256 + j] * amp
                            if (j === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y)
                        }
                        ctx.lineWidth = 1
                        ctx.strokeStyle = "rgb(" + cols[c][0] + "," + cols[c][1] + "," + cols[c][2] + ")"
                        ctx.stroke()
                        ctx.beginPath(); ctx.moveTo(0, base + 0.5); ctx.lineTo(w, base + 0.5)
                        ctx.lineWidth = 1; ctx.strokeStyle = "rgba(168,137,47,0.35)"; ctx.stroke()
                    }
                }
            }
            Canvas {
                id: grat
                objectName: "scopeGraticule"
                anchors.fill: parent
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()
                Connections {
                    target: root
                    function onKindChanged() { grat.requestPaint() }
                    function onSkinToneChanged() { grat.requestPaint() }
                    function onTargetsChanged() { grat.requestPaint() }
                    function onGratLevelChanged() { grat.requestPaint() }
                }
                Connections { target: Scopes; function onVectorZoomChanged() { grat.requestPaint() } }
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.reset()
                    var w = width, h = height
                    var ga = root.gratAlpha
                    var gold = "rgba(168,137,47," + Math.min(1, 0.85 * ga) + ")", goldDim = "rgba(168,137,47," + Math.min(1, 0.45 * ga) + ")"
                    ctx.lineWidth = 1
                    ctx.font = "11px sans-serif"
                    if (root.kind === "cie") {
                        // CIE 1931 xy, both axes 0..0.9
                        var sc = w / 0.9
                        var px = function(x) { return x * sc }
                        var py = function(y) { return h - y * sc }
                        ctx.strokeStyle = goldDim
                        for (var gq = 1; gq <= 8; gq++) {
                            ctx.beginPath(); ctx.moveTo(Math.round(px(gq / 10)) + 0.5, 0); ctx.lineTo(Math.round(px(gq / 10)) + 0.5, h)
                            ctx.moveTo(0, Math.round(py(gq / 10)) + 0.5); ctx.lineTo(w, Math.round(py(gq / 10)) + 0.5); ctx.stroke()
                        }
                        var loc = [[.1741,.0050],[.1733,.0048],[.1714,.0051],[.1644,.0109],[.1440,.0297],[.0913,.1327],[.0454,.2950],
                                   [.0082,.5384],[.0139,.7502],[.0743,.8338],[.1547,.8059],[.2296,.7543],[.3016,.6923],[.3731,.6245],
                                   [.4441,.5547],[.5125,.4866],[.5752,.4242],[.6270,.3725],[.6915,.3083],[.7190,.2809],[.7300,.2700],[.7347,.2653]]
                        ctx.strokeStyle = "rgba(255,255,255,0.75)"
                        ctx.beginPath(); ctx.moveTo(px(loc[0][0]), py(loc[0][1]))
                        for (var li = 1; li < loc.length; li++) ctx.lineTo(px(loc[li][0]), py(loc[li][1]))
                        ctx.closePath(); ctx.stroke()
                        // Rec.709 triangle + D65
                        ctx.strokeStyle = "rgba(255,190,120,0.9)"
                        ctx.beginPath(); ctx.moveTo(px(.64), py(.33)); ctx.lineTo(px(.30), py(.60)); ctx.lineTo(px(.15), py(.06)); ctx.closePath(); ctx.stroke()
                        ctx.fillStyle = "rgba(255,255,255,0.95)"
                        ctx.beginPath(); ctx.arc(px(.3127), py(.3290), 3, 0, Math.PI * 2); ctx.fill()
                        ctx.fillText("D65", px(.3127) + 5, py(.3290) - 4)
                    } else if (root.kind === "vectorscope") {
                        var cx = w / 2, cy = h / 2, R = Math.min(w, h) / 2 - 1
                        ctx.strokeStyle = gold
                        ctx.beginPath(); ctx.arc(cx, cy, R, 0, Math.PI * 2); ctx.stroke()
                        ctx.beginPath(); ctx.moveTo(cx - R, cy + 0.5); ctx.lineTo(cx + R, cy + 0.5)
                        ctx.moveTo(cx + 0.5, cy - R); ctx.lineTo(cx + 0.5, cy + R); ctx.stroke()
                        // ticks inside the circle every 5 degrees, longer every 10
                        ctx.beginPath()
                        for (var deg = 0; deg < 360; deg += 5) {
                            var an = deg * Math.PI / 180, len = (deg % 10 === 0 ? 0.06 : 0.035) * R
                            ctx.moveTo(cx + Math.cos(an) * R, cy - Math.sin(an) * R)
                            ctx.lineTo(cx + Math.cos(an) * (R - len), cy - Math.sin(an) * (R - len))
                        }
                        ctx.stroke()
                        var zk = 2 * R * 0.78 * (Scopes.vectorZoom === 2 ? 2 : 1)   // full chroma -> px
                        // skin tone indicator: the line at 123 degrees (between R and Y) from the centre
                        if (root.skinTone) {
                            var sa = 123 * Math.PI / 180
                            ctx.strokeStyle = "rgba(230,200,160,0.85)"
                            ctx.beginPath(); ctx.moveTo(cx, cy); ctx.lineTo(cx + Math.cos(sa) * R, cy - Math.sin(sa) * R); ctx.stroke()
                        }
                        // colour-bar targets (75% or 100%): corner brackets + label
                        var lv = root.targets === 100 ? 1.0 : 0.75
                        var t = [["R", 1, 0, 0], ["M", 1, 0, 1], ["B", 0, 0, 1], ["C", 0, 1, 1], ["G", 0, 1, 0], ["Y", 1, 1, 0]]
                        ctx.fillStyle = gold
                        ctx.strokeStyle = gold
                        ctx.font = "bold 13px sans-serif"
                        var s = Math.max(10, R * 0.09), q = s * 0.32
                        for (var k = 0; k < t.length; k++) {
                            var r = lv * t[k][1], g = lv * t[k][2], b = lv * t[k][3]
                            var yy = 0.2126 * r + 0.7152 * g + 0.0722 * b
                            var u = (b - yy) / 1.8556, v = (r - yy) / 1.5748
                            var bx = cx + u * zk, by = cy - v * zk, x0 = bx - s, y0 = by - s, x1 = bx + s, y1 = by + s
                            ctx.beginPath()
                            ctx.moveTo(x0, y0 + q); ctx.lineTo(x0, y0); ctx.lineTo(x0 + q, y0)
                            ctx.moveTo(x1 - q, y0); ctx.lineTo(x1, y0); ctx.lineTo(x1, y0 + q)
                            ctx.moveTo(x0, y1 - q); ctx.lineTo(x0, y1); ctx.lineTo(x0 + q, y1)
                            ctx.moveTo(x1 - q, y1); ctx.lineTo(x1, y1); ctx.lineTo(x1, y1 - q)
                            ctx.stroke()
                            ctx.fillText(t[k][0], x1 + 5, y1 + 11)
                        }
                    } else if (root.kind === "histogram") {
                        // 10-bit scale: vertical lines every 128 codes, minor ticks every 32 at the top
                        for (var q2 = 0; q2 <= 8; q2++) {
                            var xv = Math.round((q2 === 8 ? 1023 : q2 * 128) / 1023 * (w - 1)) + 0.5
                            ctx.strokeStyle = goldDim
                            ctx.beginPath(); ctx.moveTo(xv, 0); ctx.lineTo(xv, h); ctx.stroke()
                        }
                        ctx.strokeStyle = gold
                        ctx.beginPath()
                        for (var m = 0; m <= 32; m++) {
                            var xm = Math.round(Math.min(1023, m * 32) / 1023 * (w - 1)) + 0.5
                            ctx.moveTo(xm, 0); ctx.lineTo(xm, m % 4 === 0 ? 8 : 4)
                        }
                        ctx.stroke()
                    } else {
                        // waveform / parade: 10-bit scale, lines every 128 codes, minor ticks every 32
                        ctx.strokeStyle = goldDim
                        for (var n = root.kind === "parade" ? 1 : 0; n <= 8; n++) {   // parade: the baseline is the white segments / axis
                            var yv = Math.round((1 - (n === 8 ? 1023 : n * 128) / 1023) * (h - 1)) + 0.5
                            ctx.beginPath(); ctx.moveTo(0, yv); ctx.lineTo(w, yv); ctx.stroke()
                        }
                        ctx.strokeStyle = gold
                        ctx.beginPath()
                        for (var mt = 0; mt <= 32; mt++) {
                            var ym = Math.round((1 - Math.min(1023, mt * 32) / 1023) * (h - 1)) + 0.5
                            ctx.moveTo(0, ym); ctx.lineTo(mt % 4 === 0 ? 7 : 4, ym)
                        }
                        ctx.stroke()
                    }
                }
            }
            // waveform / parade: horizontal tick axis below the plot (one per parade panel)
            Canvas {
                id: paradeAxis
                objectName: "paradeAxis"
                visible: root.kind === "parade" || root.kind === "waveform"
                y: plot.height + 1
                width: plot.width
                height: 10
                onWidthChanged: requestPaint()
                Connections { target: Scopes; function onRevisionChanged() { paradeAxis.requestPaint() } }
                Connections { target: root; function onKindChanged() { paradeAxis.requestPaint() }
                                             function onGratLevelChanged() { paradeAxis.requestPaint() } }
                Connections { target: Scopes; function onParadeOptionsChanged() { paradeAxis.requestPaint() } }
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.reset()
                    if (root.kind !== "parade" && root.kind !== "waveform") return
                    ctx.strokeStyle = "rgba(168,137,47," + Math.min(1, 0.85 * root.gratAlpha) + ")"
                    ctx.lineWidth = 1
                    ctx.beginPath()
                    if (root.kind === "waveform") {
                        // 32 steps across the picture width, a longer tick every 4
                        for (var wi = 0; wi <= 32; wi++) {
                            var wx = Math.round(wi / 32 * (width - 1)) + 0.5
                            ctx.moveTo(wx, 0); ctx.lineTo(wx, wi % 4 === 0 ? 8 : 4)
                        }
                        ctx.stroke()
                        return
                    }
                    var np = Scopes.paradePanels > 0 ? Scopes.paradePanels : 3
                    var iw = img.implicitWidth > 0 ? img.implicitWidth : 1, g = Scopes.paradeGap
                    var pw = (iw - (np - 1) * g) / np, k = width / iw
                    for (var c = 0; c < np; c++) {
                        var x0 = c * (pw + g) * k
                        for (var i = 0; i <= 16; i++) {
                            var x = Math.round(x0 + i / 16 * pw * k) + 0.5
                            ctx.moveTo(x, 0); ctx.lineTo(x, i % 4 === 0 ? 8 : 4)
                        }
                    }
                    ctx.stroke()
                }
            }
            // 10-bit level labels: left margin (waveform, parade), top (histogram)
            // reference level lines (parade menu)
            Repeater {
                model: root.kind === "parade" && root.showRef ? 2 : 0
                delegate: Rectangle {
                    required property int index
                    objectName: index === 0 ? "scopeRefLow" : "scopeRefHigh"
                    width: plot.width
                    height: 1
                    y: Math.round((1 - (index === 0 ? root.refLow : root.refHigh) / 1023) * (plot.height - 1))
                    // light, as in Resolve (Low 0 / High 1023 = light lines on the plot's bottom / top edge)
                    color: "#d4d6d8"
                    z: 2
                }
            }
            Repeater {
                model: (root.kind === "waveform" || root.kind === "parade") && root.gratLevel > 0.01 ? 9 : 0
                delegate: Text {
                    objectName: "scopeLevelLabel"
                    required property int index
                    x: -plot.m
                    y: Math.round((1 - (index === 8 ? 1023 : index * 128) / 1023) * (plot.height - 1)) - height / 2
                    width: plot.m - 8
                    horizontalAlignment: Text.AlignRight
                    text: String(index === 8 ? 1023 : index * 128)
                    color: plot.gold          // fixed colour: the Graticule slider dims only the lines; the numbers
                    font.pixelSize: 13        // vanish only with the slider all the way left (Resolve)
                }
            }
            Repeater {
                model: root.kind === "histogram" ? 9 : 0
                delegate: Text {
                    required property int index
                    x: Math.round((index === 8 ? 1 : index * 128 / 1023) * (plot.width - 1)) - width / 2
                    y: -height - 4
                    text: String(index === 8 ? 1023 : index * 128)
                    color: plot.gold
                    font.pixelSize: 13
                }
            }
        }
    }
}
