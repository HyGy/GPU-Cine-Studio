.pragma library
// Flip and Rotate for what is drawn over the picture (ObjectLinks.turns gives the matrices).
// [a, b, c, d]: x = a x + b y, y = c x + d y, from the picture's middle, in fractions of its size.
var NONE = [1, 0, 0, 1]

function some(m) { return m.some(function(v, i) { return Math.abs(v - NONE[i]) > 1e-9 }) }
function times(a, b) { return [a[0] * b[0] + a[1] * b[2], a[0] * b[1] + a[1] * b[3], a[2] * b[0] + a[3] * b[2], a[2] * b[1] + a[3] * b[3]] }
function inverse(m) {
    var d = m[0] * m[3] - m[1] * m[2]
    return [m[3] / d, -m[1] / d, -m[2] / d, m[0] / d]
}
// a point, 0..1 in the picture
function point(m, x, y) { return [m[0] * (x - 0.5) + m[1] * (y - 0.5) + 0.5, m[2] * (x - 0.5) + m[3] * (y - 0.5) + 0.5] }
// for a Matrix4x4 of an item on which the picture is `pic`
function matrix(m, pic) {
    var cx = pic.x + pic.width / 2, cy = pic.y + pic.height / 2, k = pic.height > 0 && pic.width > 0 ? pic.width / pic.height : 1
    var b = m[1] * k, c = m[2] / k
    return Qt.matrix4x4(m[0], b, 0, cx - m[0] * cx - b * cy, c, m[3], 0, cy - c * cx - m[3] * cy, 0, 0, 1, 0, 0, 0, 0, 1)
}

// What was followed in the recording (samples {t, x, y, s, r}, WindowTrack.js) as it is seen in the
// input of a node after a Flip or Rotate. turn(i): the node's `before` at sample i; at: that of the
// picture the window was on; pan, tilt: the window there, 0..100; k: width / height of the picture.
function follow(samples, turn, at, pan, tilt, k) {
    // in heights of the picture, so that a turn is a turn
    var px = function(m) { return [m[0], m[1] * k, m[2] / k, m[3]] }
    var size = function(m) { return Math.sqrt(Math.abs(m[0] * m[3] - m[1] * m[2])) }
    var home = point(at, pan / 100, 1 - tilt / 100), last = 0
    return samples.map(function(p, i) {
        var m = turn(i), a = -p.r * Math.PI / 180, c = Math.cos(a), s = Math.sin(a)
        var q = point(inverse(m), home[0] + p.x / 100, home[1] - p.y / 100)
        var l = times(inverse(px(m)), times([c, -s, s, c], px(at)))
        var r = -Math.atan2(l[2] - l[1], l[0] + l[3]) * 180 / Math.PI
        r += 360 * Math.round((last - r) / 360)
        last = r
        return { t: p.t, x: q[0] * 100 - pan, y: (1 - q[1]) * 100 - tilt, s: p.s * size(at) / size(m), r: r }
    })
}
