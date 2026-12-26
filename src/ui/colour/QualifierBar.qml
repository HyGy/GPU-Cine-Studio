import QtQuick

// One qualifier range bar (Resolve: the Hue / Saturation / Luminance strips).
// kind "hue": a cyclic hue strip, the range is center +- width/2 (wrapping),
// soft extends it; "sat" / "lum" / "red" / "green" / "blue": a 0..100 ramp with
// a low..high range and low / high softness. All values are Resolve's 0..100.
// Drag in the range = move it, near a range edge = resize it; a press on an
// empty bar starts a range there. Values go out through changed(prop, value).
Item {
    id: root
    property string kind: "hue"
    property var v: ({})                 // {on, center, width, soft, sym} or {on, low, high, lsoft, hsoft}
    signal changed(string prop, real value)
    signal began()
    signal finished()

    implicitHeight: 30
    readonly property bool cyclic: kind === "hue"
    readonly property real inset: 2

    function frac(x) { return Math.max(0, Math.min(1, (x - inset) / (width - 2 * inset))) }
    function px(f) { return inset + f * (width - 2 * inset) }

    // hue strip: x -> hue like Resolve's bar (violet at the left, red at ~22%, blue near the right)
    function hueAt(f) { return ((f * 360 + 280) % 360) / 360 }

    Canvas {
        id: cv
        anchors.fill: parent
        property var vv: root.v
        onVvChanged: requestPaint()
        onWidthChanged: requestPaint()
        onPaint: {
            var c = getContext("2d"); c.reset()
            var w = width, h = height, y0 = 3, bh = h - 6
            // the ramp
            var g = c.createLinearGradient(root.inset, 0, w - root.inset, 0)
            if (root.cyclic) {
                for (var i = 0; i <= 12; i++) g.addColorStop(i / 12, Qt.hsva(root.hueAt(i / 12), 0.9, 0.85, 1))
            } else if (root.kind === "sat") {
                g.addColorStop(0, "#7a7a7a"); g.addColorStop(1, "#7a1fd6")
            } else if (root.kind === "lum") {
                g.addColorStop(0, "#000000"); g.addColorStop(1, "#8f8399")
            } else {
                var col = root.kind === "red" ? "#d03030" : root.kind === "green" ? "#30b030" : "#3050e0"
                g.addColorStop(0, "#000000"); g.addColorStop(1, col)
            }
            c.fillStyle = g
            c.fillRect(root.inset, y0, w - 2 * root.inset, bh)
            c.strokeStyle = "#5a5d62"; c.lineWidth = 1
            c.strokeRect(root.inset - 0.5, y0 - 0.5, w - 2 * root.inset + 1, bh + 1)
            var v = root.v || {}
            if (!v.on) {                                     // range switched off: the bar is dimmed
                c.fillStyle = "rgba(20,22,25,0.55)"; c.fillRect(root.inset, y0, w - 2 * root.inset, bh)
            }
            // the selected range: outside dimmed, the soft edges as a ramp, white edge marks
            var segs = []                                    // [lo, hi] fractions, soft lo / hi
            var sl = 0, sh = 0
            if (root.cyclic) {
                if ((v.width || 0) <= 0) return
                var cc = (v.center || 0) / 100, hw = (v.width || 0) / 200
                var sym = (v.sym || 0) / 100
                sl = (v.soft || 0) / 100 * (sym > 0 ? 1 - sym : 1); sh = (v.soft || 0) / 100 * (sym < 0 ? 1 + sym : 1)
                segs.push([cc - hw, cc + hw])
            } else {
                if ((v.high || 0) <= (v.low || 0)) return
                segs.push([(v.low || 0) / 100, (v.high || 0) / 100])
                sl = (v.lsoft || 0) / 100; sh = (v.hsoft || 0) / 100
            }
            var lo = segs[0][0], hi = segs[0][1]
            c.fillStyle = "rgba(10,10,12,0.62)"
            var shade = function(a, b) {                       // dim [a, b] (fractions, may wrap for hue)
                if (b <= a) return
                if (root.cyclic) {
                    var a1 = ((a % 1) + 1) % 1, len = b - a
                    if (len >= 1) { c.fillRect(root.px(0), y0, root.px(1) - root.px(0), bh); return }
                    if (a1 + len <= 1) c.fillRect(root.px(a1), y0, root.px(a1 + len) - root.px(a1), bh)
                    else { c.fillRect(root.px(a1), y0, root.px(1) - root.px(a1), bh); c.fillRect(root.px(0), y0, root.px(a1 + len - 1) - root.px(0), bh) }
                } else {
                    a = Math.max(0, a); b = Math.min(1, b)
                    if (b > a) c.fillRect(root.px(a), y0, root.px(b) - root.px(a), bh)
                }
            }
            if (root.cyclic) shade(hi + sh, lo - sl + 1)
            else { shade(0, lo - sl); shade(hi + sh, 1) }
            // soft parts half dimmed
            c.fillStyle = "rgba(10,10,12,0.3)"
            shade(lo - sl, lo); shade(hi, hi + sh)
            // edge marks
            c.strokeStyle = "#ffffff"; c.lineWidth = 1.5
            var mark = function(f) { f = root.cyclic ? ((f % 1) + 1) % 1 : Math.max(0, Math.min(1, f)); var x = Math.round(root.px(f)) + 0.5
                                     c.beginPath(); c.moveTo(x, y0 - 2); c.lineTo(x, y0 + bh + 2); c.stroke() }
            mark(lo); mark(hi)
            c.strokeStyle = "rgba(255,255,255,0.5)"; c.lineWidth = 1
            if (sl > 0) mark(lo - sl)
            if (sh > 0) mark(hi + sh)
        }
    }

    MouseArea {
        id: ma
        objectName: "qualifierBarMouse_" + root.kind
        anchors.fill: parent
        property string grab: ""             // "move" | "lo" | "hi"
        property real f0: 0
        property real a0: 0                  // center / low at press
        property real b0: 0                  // width / high at press
        onPressed: function(m) {
            var f = root.frac(m.x), v = root.v || {}
            root.began()
            if (root.cyclic) {
                var cc = (v.center || 0) / 100, hw = (v.width || 0) / 200
                var d = ((f - cc + 1.5) % 1) - 0.5           // signed distance on the ring
                if ((v.width || 0) <= 0) {                   // empty: start a range at the press
                    root.changed("on", 1); root.changed("center", f * 100); root.changed("width", 10)
                    grab = "hi"; a0 = f * 100; b0 = 10
                } else if (Math.abs(Math.abs(d) - hw) < 0.02) {
                    grab = d < 0 ? "lo" : "hi"; a0 = v.center; b0 = v.width
                } else {
                    grab = "move"; a0 = v.center; b0 = v.width
                }
            } else {
                var lo = (v.low || 0) / 100, hi = (v.high || 0) / 100
                if (hi <= lo) {
                    root.changed("on", 1); root.changed("low", f * 100); root.changed("high", Math.min(100, f * 100 + 10))
                    grab = "hi"; a0 = f * 100; b0 = Math.min(100, f * 100 + 10)
                } else if (Math.abs(f - lo) < 0.025 || Math.abs(f - hi) < 0.025) {
                    grab = Math.abs(f - lo) < Math.abs(f - hi) ? "lo" : "hi"; a0 = v.low; b0 = v.high
                } else {
                    grab = "move"; a0 = v.low; b0 = v.high
                }
            }
            f0 = f
        }
        onPositionChanged: function(m) {
            if (!pressed) return
            var f = root.frac(m.x), df = (f - f0) * 100
            if (root.cyclic) {
                if (grab === "move") root.changed("center", ((a0 + df) % 100 + 100) % 100)
                else root.changed("width", Math.max(0, Math.min(100, b0 + (grab === "hi" ? 2 : -2) * df)))
            } else {
                if (grab === "move") {
                    var span = b0 - a0, lo = Math.max(0, Math.min(100 - span, a0 + df))
                    root.changed("low", lo); root.changed("high", lo + span)
                } else if (grab === "lo") root.changed("low", Math.max(0, Math.min(b0, a0 + df)))
                else root.changed("high", Math.max(a0, Math.min(100, b0 + df)))
            }
        }
        onReleased: root.finished()
    }
}
