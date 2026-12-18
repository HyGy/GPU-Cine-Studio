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
            readonly property real m: 22              // room for the labels on the left
            x: square ? m + Math.max(0, (parent.width - m - Math.min(parent.width - m, parent.height - 8)) / 2) : m
            y: 4
            width: square ? Math.min(parent.width - m - 4, parent.height - 8) : parent.width - m - 4
            height: square ? width : parent.height - 8

            Image {
                id: img
                objectName: "scopeImage"
                anchors.fill: parent
                fillMode: Image.Stretch
                cache: false
                smooth: true
                mipmap: true
                source: "image://scope/" + root.kind + "/" + Scopes.revision
            }
            Canvas {
                id: grat
                objectName: "scopeGraticule"
                anchors.fill: parent
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()
                Connections { target: root; function onKindChanged() { grat.requestPaint() } }
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.reset()
                    var w = width, h = height
                    ctx.lineWidth = 1
                    ctx.font = "10px sans-serif"
                    if (root.kind === "cie") {
                        // CIE 1931 xy, both axes 0..0.9
                        var sc = w / 0.9
                        var px = function(x) { return x * sc }
                        var py = function(y) { return h - y * sc }
                        ctx.strokeStyle = "rgba(255,255,255,0.14)"
                        for (var gq = 1; gq <= 8; gq++) {
                            ctx.beginPath(); ctx.moveTo(px(gq / 10), 0); ctx.lineTo(px(gq / 10), h)
                            ctx.moveTo(0, py(gq / 10)); ctx.lineTo(w, py(gq / 10)); ctx.stroke()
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
                        ctx.font = "10px sans-serif"
                        ctx.fillText("D65", px(.3127) + 5, py(.3290) - 4)
                    } else if (root.kind === "vectorscope") {
                        var cx = w / 2, cy = h / 2
                        ctx.strokeStyle = "rgba(255,255,255,0.28)"
                        ctx.beginPath(); ctx.moveTo(0, cy); ctx.lineTo(w, cy); ctx.moveTo(cx, 0); ctx.lineTo(cx, h); ctx.stroke()
                        var radii = [0.5, 0.375, 0.25, 0.125]
                        for (var i = 0; i < radii.length; i++) {
                            ctx.beginPath(); ctx.arc(cx, cy, radii[i] * w, 0, Math.PI * 2); ctx.stroke()
                        }
                        // skin-tone line: 123 degrees from +Cb, +Cr up
                        ctx.strokeStyle = "rgba(255,190,120,0.9)"
                        var a = 123 * Math.PI / 180
                        ctx.beginPath(); ctx.moveTo(cx, cy)
                        ctx.lineTo(cx + Math.cos(a) * 0.5 * w, cy - Math.sin(a) * 0.5 * h); ctx.stroke()
                        // 75% colour-bar targets
                        var t = [["R", 1, 0, 0], ["Mg", 1, 0, 1], ["B", 0, 0, 1], ["Cy", 0, 1, 1], ["G", 0, 1, 0], ["Yl", 1, 1, 0]]
                        ctx.fillStyle = "rgba(255,255,255,0.8)"
                        ctx.strokeStyle = "rgba(255,255,255,0.8)"
                        for (var k = 0; k < t.length; k++) {
                            var r = 0.75 * t[k][1], g = 0.75 * t[k][2], b = 0.75 * t[k][3]
                            var yy = 0.2126 * r + 0.7152 * g + 0.0722 * b
                            var u = (b - yy) / 1.8556, v = (r - yy) / 1.5748
                            var px = cx + u * w, py = cy - v * h, s = Math.max(6, w * 0.035)
                            ctx.strokeRect(px - s / 2, py - s / 2, s, s)
                            ctx.fillText(t[k][0], px + s / 2 + 2, py - s / 2)
                        }
                    } else if (root.kind === "histogram") {
                        ctx.strokeStyle = "rgba(255,255,255,0.22)"
                        for (var q = 0; q <= 4; q++) {
                            var x = Math.round(q * (w - 1) / 4) + 0.5
                            ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke()
                        }
                    } else {
                        ctx.strokeStyle = "rgba(255,255,255,0.25)"
                        for (var n = 0; n <= 4; n++) {
                            var yv = Math.round((1 - n / 4) * (h - 1)) + 0.5
                            ctx.beginPath(); ctx.moveTo(0, yv); ctx.lineTo(w, yv); ctx.stroke()
                        }
                        if (root.kind === "parade") {
                            ctx.strokeStyle = "rgba(255,255,255,0.4)"
                            for (var c = 1; c < 3; c++) {
                                var xv = Math.round(c * w / 3) + 0.5
                                ctx.beginPath(); ctx.moveTo(xv, 0); ctx.lineTo(xv, h); ctx.stroke()
                            }
                        }
                    }
                }
            }
            // level / bin labels in the left margin (waveform, parade, histogram)
            Repeater {
                model: root.kind === "vectorscope" || root.kind === "histogram" || root.kind === "cie" ? 0 : 5
                delegate: Text {
                    required property int index
                    x: -plot.m
                    y: Math.round((1 - index / 4) * (plot.height - 1)) - height / 2
                    width: plot.m - 3
                    horizontalAlignment: Text.AlignRight
                    text: String(index * 25)
                    color: "#8a8f96"
                    font.pixelSize: 10
                }
            }
            Repeater {
                model: root.kind === "histogram" ? 5 : 0
                delegate: Text {
                    required property int index
                    x: Math.round(index * (plot.width - 1) / 4) - width / 2
                    y: plot.height - height - 1
                    text: String(index * 25)
                    color: "#8a8f96"
                    font.pixelSize: 10
                }
            }
        }
    }
}
