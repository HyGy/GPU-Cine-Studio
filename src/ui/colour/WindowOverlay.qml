import QtQuick
import "WindowTrack.js" as WT

// The node's windows drawn over the monitor picture (Resolve: the window
// outlines on the viewer). `pic` is the picture rectangle in
// this item's coordinates. Inner outline white, the softness outline dimmer;
// the selected window gets handles: drag inside = Pan / Tilt, the right handle
// = Size, the top handle = Rotate. Values in Resolve's display scale (Pan /
// Tilt / Size / Aspect 50 = centred / default), written to ColourStaticStore.
Item {
    id: root
    property var store: null
    property string clipId: ""
    property string nodeId: ""
    property rect pic: Qt.rect(0, 0, width, height)

    readonly property var ownWins: store && nodeId !== "" ? (store.revision, store.windows(clipId, nodeId)) : []
    readonly property var wins: ownWins.map(WT.shown)         // where the tracker has them now
    readonly property int sel: store && nodeId !== "" ? (store.revision, store.selectedWindow(clipId, nodeId)) : -1

    // geometry of window w in item pixels: centre, half extents, rotation (radians)
    function geo(w) {
        var a = Math.pow(2, (w.aspect - 50) / 25)
        var hs = pic.height * 0.25 * (w.size / 50)
        return { cx: pic.x + w.pan / 100 * pic.width, cy: pic.y + (1 - w.tilt / 100) * pic.height,
                 hw: hs * a, hh: hs / a, rot: -w.rotate * Math.PI / 180,
                 soft: w.soft1 / 100 * pic.height * 0.5,
                 // linear: top, bottom, left, right; polygon / curve: outwards, inwards
                 sides: [w.soft1, w.soft2, w.soft3, w.soft4].map(function(s) { return (s || 0) / 100 * pic.height * 0.5 }),
                 out: (w.outside || 0) / 100 * pic.height * 0.5, inn: (w.inside || 0) / 100 * pic.height * 0.5 }
    }
    function toLocal(g, x, y) {                 // item -> window-local (unrotated, centred)
        var dx = x - g.cx, dy = y - g.cy, c = Math.cos(-g.rot), s = Math.sin(-g.rot)
        return { x: dx * c - dy * s, y: dx * s + dy * c }
    }
    // a polygon / curve point (window-local, relative to the size) -> item coordinates
    function pointItem(g, p) {
        var x = p[0] * 2 * g.hw, y = p[1] * 2 * g.hh, c = Math.cos(g.rot), s = Math.sin(g.rot)
        return { x: g.cx + x * c - y * s, y: g.cy + x * s + y * c }
    }
    function pointAt(g, w, x, y) {
        if (!w.points) return -1
        for (var k = 0; k < w.points.length; k++) { var q = pointItem(g, w.points[k]); if (Math.hypot(x - q.x, y - q.y) < 8) return k }
        return -1
    }
    // the outline segment (between point k and k+1) nearest to (x, y), within 8 px, or -1
    function segmentAt(g, w, x, y) {
        if (!w.points) return -1
        var best = -1, bd = 8
        for (var k = 0; k < w.points.length; k++) {
            var a = pointItem(g, w.points[k]), b = pointItem(g, w.points[(k + 1) % w.points.length])
            var dx = b.x - a.x, dy = b.y - a.y, L = dx * dx + dy * dy
            var t = L > 0 ? Math.max(0, Math.min(1, ((x - a.x) * dx + (y - a.y) * dy) / L)) : 0
            var d = Math.hypot(x - (a.x + t * dx), y - (a.y + t * dy))
            if (d < bd) { bd = d; best = k }
        }
        return best
    }
    function handles(g) {                       // size handle (right), rotate handle (top), item coords
        var c = Math.cos(g.rot), s = Math.sin(g.rot)
        var rx = g.hw, ty = -g.hh - 18
        return { size: { x: g.cx + rx * c, y: g.cy + rx * s }, rot: { x: g.cx - ty * s, y: g.cy + ty * c } }
    }

    Canvas {
        id: cv
        objectName: "windowOverlayCanvas"
        anchors.fill: parent
        property int rev: root.store ? root.store.revision : 0
        onRevChanged: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        Connections { target: root; function onPicChanged() { cv.requestPaint() } function onNodeIdChanged() { cv.requestPaint() } }
        onPaint: {
            var c = getContext("2d"); c.reset()
            c.save()
            c.beginPath(); c.rect(root.pic.x, root.pic.y, root.pic.width, root.pic.height); c.clip()
            for (var i = 0; i < root.wins.length; i++) {
                var w = root.wins[i]
                if (!w.on && i !== root.sel) continue
                var g = root.geo(w), selected = i === root.sel
                c.save()
                c.translate(g.cx, g.cy); c.rotate(g.rot)
                var shape = function(grow) {
                    c.beginPath()
                    var hw = g.hw + grow, hh = g.hh + grow
                    if (w.type === "linear") c.rect(-hw, -hh, 2 * hw, 2 * hh)
                    else if (w.type === "circle") c.ellipse(-hw, -hh, 2 * hw, 2 * hh)
                    else if (w.type === "polygon" || w.type === "curve") {
                        var p = w.points, kx = 2 * g.hw, ky = 2 * g.hh
                        var sx = (kx + 2 * grow) / kx, sy = (ky + 2 * grow) / ky
                        if (w.type === "polygon") {
                            c.moveTo(p[0][0] * kx * sx, p[0][1] * ky * sy)
                            for (var k = 1; k < p.length; k++) c.lineTo(p[k][0] * kx * sx, p[k][1] * ky * sy)
                            c.closePath()
                        } else {                        // closed smooth curve through the points
                            var n = p.length, P = function(j) { var q = p[(j + n) % n]; return [q[0] * kx * sx, q[1] * ky * sy] }
                            var s0 = P(0); c.moveTo(s0[0], s0[1])
                            for (var j = 0; j < n; j++) {
                                var p0 = P(j - 1), p1 = P(j), p2 = P(j + 1), p3 = P(j + 2)
                                c.bezierCurveTo(p1[0] + (p2[0] - p0[0]) / 6, p1[1] + (p2[1] - p0[1]) / 6,
                                                p2[0] - (p3[0] - p1[0]) / 6, p2[1] - (p3[1] - p1[1]) / 6, p2[0], p2[1])
                            }
                            c.closePath()
                        }
                    }
                }
                if (w.type === "gradient") {
                    // a line across the picture through the centre; the arrow points to the full side
                    var L = Math.hypot(root.pic.width, root.pic.height)
                    c.strokeStyle = selected ? "#ffffff" : "rgba(255,255,255,0.5)"; c.lineWidth = 1.5
                    c.beginPath(); c.moveTo(-L, 0); c.lineTo(L, 0); c.stroke()
                    c.setLineDash([4, 4]); c.strokeStyle = "rgba(255,255,255,0.45)"
                    c.beginPath(); c.moveTo(-L, -g.soft - 4); c.lineTo(L, -g.soft - 4); c.moveTo(-L, g.soft + 4); c.lineTo(L, g.soft + 4); c.stroke()
                    c.setLineDash([])
                    c.strokeStyle = selected ? "#ffffff" : "rgba(255,255,255,0.5)"
                    c.beginPath(); c.moveTo(0, 0); c.lineTo(0, -g.hh); c.moveTo(-5, -g.hh + 7); c.lineTo(0, -g.hh); c.lineTo(5, -g.hh + 7); c.stroke()
                } else {
                    c.lineWidth = 1.5
                    c.strokeStyle = selected ? "#ffffff" : "rgba(255,255,255,0.5)"
                    shape(0); c.stroke()
                    var drawn = w.type === "polygon" || w.type === "curve"
                    c.setLineDash([4, 4]); c.lineWidth = 1
                    c.strokeStyle = selected ? "rgba(255,180,90,0.9)" : "rgba(255,180,90,0.45)"
                    if (w.type === "linear") {
                        var e = g.sides
                        if (Math.max(e[0], e[1], e[2], e[3]) > 0.5) {
                            c.beginPath(); c.rect(-g.hw - e[2], -g.hh - e[0], 2 * g.hw + e[2] + e[3], 2 * g.hh + e[0] + e[1]); c.stroke()
                        }
                    } else if (drawn) {
                        if (g.out > 0.5) { shape(g.out); c.stroke() }
                        if (g.inn > 0.5) { shape(-Math.min(g.inn, g.hw, g.hh)); c.stroke() }
                    } else if (g.soft > 0.5) { shape(g.soft); c.stroke() }
                    c.setLineDash([])
                    if (drawn) {
                        c.fillStyle = selected ? "#ffffff" : "rgba(255,255,255,0.5)"
                        for (var m = 0; m < w.points.length; m++) { c.beginPath(); c.arc(w.points[m][0] * 2 * g.hw, w.points[m][1] * 2 * g.hh, selected ? 4 : 2.5, 0, 2 * Math.PI); c.fill() }
                    }
                }
                c.restore()
                if (selected) {
                    var h = root.handles(g)
                    c.fillStyle = "#ffffff"; c.strokeStyle = "#202020"; c.lineWidth = 1
                    c.beginPath(); c.arc(g.cx, g.cy, 3, 0, 2 * Math.PI); c.fill()
                    c.beginPath(); c.rect(h.size.x - 4, h.size.y - 4, 8, 8); c.fill(); c.stroke()
                    c.beginPath(); c.arc(h.rot.x, h.rot.y, 4.5, 0, 2 * Math.PI); c.fill(); c.stroke()
                }
            }
            c.restore()
        }
    }

    MouseArea {
        id: ma
        objectName: "windowOverlayMouse"
        anchors.fill: parent
        property string mode: ""
        property var w0: null
        property var g0: null
        property real x0: 0
        property real y0: 0
        property int pointIdx: -1
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        readonly property bool editable: {
            var w = root.sel >= 0 && root.sel < root.wins.length ? root.wins[root.sel] : null
            return !!w && (w.type === "polygon" || w.type === "curve")
        }
        // Polygon / Curve: drag a point to move it, double-click the outline to add a
        // point there, right-click a point to remove it (at least 3 stay).
        onDoubleClicked: function(m) {
            var w = root.sel >= 0 && root.sel < root.wins.length ? root.wins[root.sel] : null
            if (!w || !editable) return
            var g = root.geo(w), k = root.segmentAt(g, w, m.x, m.y)
            if (k < 0) return
            var l = root.toLocal(g, m.x, m.y)
            var pts = JSON.parse(JSON.stringify(w.points))
            pts.splice(k + 1, 0, [Math.round(l.x / (2 * g.hw) * 1000) / 1000, Math.round(l.y / (2 * g.hh) * 1000) / 1000])
            root.store.setWindow(root.clipId, root.nodeId, root.sel, "points", pts)
        }
        onPressed: function(m) {
            mode = ""
            var w = root.sel >= 0 && root.sel < root.wins.length ? root.wins[root.sel] : null
            if (!w) { m.accepted = false; return }
            var g = root.geo(w), h = root.handles(g)
            var pk = editable ? root.pointAt(g, w, m.x, m.y) : -1
            if (m.button === Qt.RightButton) {
                if (pk >= 0 && w.points.length > 3) {
                    var pts = JSON.parse(JSON.stringify(w.points))
                    pts.splice(pk, 1)
                    root.store.setWindow(root.clipId, root.nodeId, root.sel, "points", pts)
                } else m.accepted = false
                return
            }
            if (pk >= 0) { mode = "point"; pointIdx = pk }
            else if (Math.hypot(m.x - h.size.x, m.y - h.size.y) < 9) mode = "size"
            else if (Math.hypot(m.x - h.rot.x, m.y - h.rot.y) < 9) mode = "rotate"
            else {
                var l = root.toLocal(g, m.x, m.y)
                var inside = w.type === "gradient" ? Math.abs(l.y) < Math.max(12, g.soft + 6)
                                                   : Math.abs(l.x) <= g.hw + 6 && Math.abs(l.y) <= g.hh + 6
                if (inside) mode = "move"
            }
            if (mode === "") { m.accepted = false; return }
            w0 = JSON.parse(JSON.stringify(root.ownWins[root.sel])); g0 = g; x0 = m.x; y0 = m.y
        }
        onPositionChanged: function(m) {
            if (!pressed || mode === "") return
            var st = root.store, ci = root.clipId, ni = root.nodeId, i = root.sel
            if (mode === "point") {
                var lp = root.toLocal(g0, m.x, m.y)
                var pts = JSON.parse(JSON.stringify(st.windows(ci, ni)[i].points))
                pts[pointIdx] = [Math.round(lp.x / (2 * g0.hw) * 1000) / 1000, Math.round(lp.y / (2 * g0.hh) * 1000) / 1000]
                st.setWindow(ci, ni, i, "points", pts)
            } else if (mode === "move") {
                st.setWindow(ci, ni, i, "pan", Math.round((w0.pan + (m.x - x0) / root.pic.width * 100) * 100) / 100)
                st.setWindow(ci, ni, i, "tilt", Math.round((w0.tilt - (m.y - y0) / root.pic.height * 100) * 100) / 100)
            } else if (mode === "size") {
                var d0 = Math.max(1, g0.hw), l = root.toLocal(g0, m.x, m.y)
                st.setWindow(ci, ni, i, "size", Math.max(1, Math.min(100, Math.round(w0.size * Math.max(1, l.x) / d0 * 100) / 100)))
            } else if (mode === "rotate") {
                var ang = Math.atan2(m.x - g0.cx, -(m.y - g0.cy)) * 180 / Math.PI
                st.setWindow(ci, ni, i, "rotate", Math.round((-ang - (w0.track ? w0.track.r || 0 : 0)) * 100) / 100)
            }
        }
        onReleased: mode = ""
    }
}
