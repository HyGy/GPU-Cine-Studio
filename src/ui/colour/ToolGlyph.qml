import QtQuick

// (kinds: wheels / primaries, curves, lut, qualifier, window + the qualifier / window tool icons)
// The small tool icons of the Colour tab (one set, used in the node boxes'
// bottom bar and in the palette headers): "primaries" (level bars),
// "curves" (an S curve), "lut" (a small cube).
Canvas {
    id: g
    property string kind: "primaries"
    property color tint: "#cfd3d8"
    width: 12; height: 12
    onKindChanged: requestPaint()
    onTintChanged: requestPaint()
    onPaint: {
        var c = getContext("2d"); c.reset()
        c.scale(width / 12, height / 12)
        c.strokeStyle = tint; c.fillStyle = tint; c.lineWidth = 1.5; c.lineJoin = "round"
        if (kind === "wheels" || kind === "primaries") {      // the colour wheel: a ring with a centre dot
            c.lineWidth = 1.2
            c.beginPath(); c.arc(6, 6, 5, 0, Math.PI * 2); c.stroke()
            c.beginPath(); c.arc(6, 6, 1.3, 0, Math.PI * 2); c.fill()
        } else if (kind === "logWheels") {                      // the colour wheel with "LOG" at its lower right
            c.lineWidth = 1.2
            c.beginPath(); c.arc(5.5, 5, 4.4, Math.PI * 0.62, Math.PI * 2.08); c.stroke()
            c.beginPath(); c.arc(5.5, 5, 1.2, 0, Math.PI * 2); c.fill()
            c.font = "bold 4.6px sans-serif"; c.textAlign = "right"; c.fillText("LOG", 12, 11.6)
        } else if (kind === "mixer") {                          // three upright sliders at different heights
            c.lineWidth = 1.1
            ;[[2, 7.5], [6, 3], [10, 5.5]].forEach(function(s) {
                c.beginPath(); c.moveTo(s[0], 1); c.lineTo(s[0], 11); c.stroke()
                c.fillRect(s[0] - 1.6, s[1], 3.2, 2)
            })
        } else if (kind === "curves") {                         // a grid with an S curve
            c.lineWidth = 0.8; c.globalAlpha = 0.6
            c.strokeRect(1, 1, 10, 10); c.beginPath(); c.moveTo(6, 1); c.lineTo(6, 11); c.moveTo(1, 6); c.lineTo(11, 6); c.stroke()
            c.globalAlpha = 1; c.lineWidth = 1.5
            c.beginPath(); c.moveTo(1, 11); c.bezierCurveTo(5, 11, 7, 1, 11, 1); c.stroke()
        } else if (kind === "qualifier" || kind === "picker" || kind === "pickerMinus" || kind === "pickerPlus") {
            // eyedropper: a slanted barrel with a bulb at the upper right
            c.lineWidth = 1.3
            c.beginPath(); c.moveTo(1.5, 10.5); c.lineTo(7, 5); c.stroke()
            c.beginPath(); c.moveTo(5.5, 3.5); c.lineTo(8.5, 6.5); c.stroke()
            c.beginPath(); c.arc(9, 3, 1.8, 0, Math.PI * 2); c.fill()
            if (kind === "pickerMinus" || kind === "pickerPlus") {
                c.lineWidth = 1.1
                c.beginPath(); c.moveTo(6.5, 10); c.lineTo(10.5, 10)
                if (kind === "pickerPlus") { c.moveTo(8.5, 8); c.lineTo(8.5, 12) }
                c.stroke()
            }
        } else if (kind === "featherMinus" || kind === "featherPlus") {
            c.lineWidth = 1.1
            c.beginPath(); c.moveTo(1.5, 9.5); c.quadraticCurveTo(2, 2.5, 9, 1.5); c.quadraticCurveTo(8, 7.5, 1.5, 9.5); c.stroke()
            c.beginPath(); c.moveTo(1.5, 9.5); c.lineTo(6, 5); c.stroke()
            c.beginPath(); c.moveTo(6.5, 10.5); c.lineTo(10.5, 10.5)
            if (kind === "featherPlus") { c.moveTo(8.5, 8.5); c.lineTo(8.5, 12) }
            c.stroke()
        } else if (kind === "invert") {                        // two arrows around a circle
            c.lineWidth = 1.1
            c.beginPath(); c.arc(6, 6, 4.2, 0.4, Math.PI - 0.4); c.stroke()
            c.beginPath(); c.arc(6, 6, 4.2, Math.PI + 0.4, 2 * Math.PI - 0.4); c.stroke()
            c.beginPath(); c.arc(6, 1.8, 1.2, 0, Math.PI * 2); c.fill()
            c.beginPath(); c.arc(6, 10.2, 1.2, 0, Math.PI * 2); c.stroke()
        } else if (kind === "window" || kind === "winCircle") {   // ellipse with handle dots
            c.lineWidth = 1.1
            c.beginPath(); c.ellipse(1.5, 3, 9, 6); c.stroke()
            if (kind === "window") {
                var hp = [[6, 3], [6, 9], [1.5, 6], [10.5, 6]]
                for (var i = 0; i < 4; i++) { c.beginPath(); c.arc(hp[i][0], hp[i][1], 1.1, 0, Math.PI * 2); c.fill() }
            }
        } else if (kind === "winLinear") {
            c.lineWidth = 1.2; c.strokeRect(2, 2.5, 8, 7)
        } else if (kind === "winPolygon") {
            c.lineWidth = 1.2
            c.beginPath(); c.moveTo(2, 10); c.lineTo(10, 2); c.stroke()
            c.beginPath(); c.arc(2, 10, 1.1, 0, Math.PI * 2); c.arc(10, 2, 1.1, 0, Math.PI * 2); c.fill()
        } else if (kind === "winCurve") {                       // pen nib
            c.lineWidth = 1.1
            c.beginPath(); c.moveTo(2, 10); c.lineTo(3, 6); c.lineTo(8, 1.5); c.lineTo(10.5, 4); c.lineTo(6, 9); c.closePath(); c.stroke()
            c.beginPath(); c.moveTo(2, 10); c.lineTo(5, 7); c.stroke()
        } else if (kind === "winGradient") {
            var gr = c.createLinearGradient(2, 2, 10, 10); gr.addColorStop(0, "#202020"); gr.addColorStop(1, tint)
            c.fillStyle = gr; c.fillRect(2, 2, 8, 8); c.strokeRect(2, 2, 8, 8)
        } else if (kind === "modeHsl") {                       // circle split in three
            c.lineWidth = 1.1
            c.beginPath(); c.arc(6, 6, 4.8, 0, Math.PI * 2); c.stroke()
            c.beginPath(); c.moveTo(6, 6); c.lineTo(6, 1.2); c.moveTo(6, 6); c.lineTo(1.9, 8.4); c.moveTo(6, 6); c.lineTo(10.1, 8.4); c.stroke()
        } else if (kind === "modeRgb") {                       // three dots
            var dp = [[6, 3.2], [3.3, 8], [8.7, 8]]
            for (var j = 0; j < 3; j++) { c.beginPath(); c.arc(dp[j][0], dp[j][1], 2.4, 0, Math.PI * 2); c.fill() }
        } else if (kind === "mask") {                          // a person cut out: dashed frame, head and shoulders
            c.lineWidth = 1
            c.beginPath(); c.arc(6, 4.4, 1.9, 0, Math.PI * 2); c.fill()
            c.beginPath(); c.moveTo(2.6, 10); c.quadraticCurveTo(2.8, 6.9, 6, 6.9); c.quadraticCurveTo(9.2, 6.9, 9.4, 10); c.closePath(); c.fill()
            c.beginPath()
            ;[[0.8, 0.8, 1, 1], [11.2, 0.8, -1, 1], [0.8, 11.2, 1, -1], [11.2, 11.2, -1, -1]].forEach(function(k) {
                c.moveTo(k[0] + 2.4 * k[2], k[1]); c.lineTo(k[0], k[1]); c.lineTo(k[0], k[1] + 2.4 * k[3])
            })
            c.stroke()
        } else if (kind === "maskPlus" || kind === "maskMinus") {   // + / - in a ring
            c.lineWidth = 1.2
            c.beginPath(); c.arc(6, 6, 5, 0, Math.PI * 2); c.stroke()
            c.beginPath(); c.moveTo(3.4, 6); c.lineTo(8.6, 6)
            if (kind === "maskPlus") { c.moveTo(6, 3.4); c.lineTo(6, 8.6) }
            c.stroke()
        } else if (kind === "maskDelete") {                    // x in a ring
            c.lineWidth = 1.2
            c.beginPath(); c.arc(6, 6, 5, 0, Math.PI * 2); c.stroke()
            c.beginPath(); c.moveTo(4.1, 4.1); c.lineTo(7.9, 7.9); c.moveTo(7.9, 4.1); c.lineTo(4.1, 7.9); c.stroke()
        } else if (kind === "maskEye") {
            c.lineWidth = 1.1
            c.beginPath(); c.moveTo(0.8, 6); c.quadraticCurveTo(6, 0.6, 11.2, 6); c.quadraticCurveTo(6, 11.4, 0.8, 6); c.closePath(); c.stroke()
            c.beginPath(); c.arc(6, 6, 1.7, 0, Math.PI * 2); c.fill()
        } else if (kind === "fx") {                            // a wand with sparks
            c.lineWidth = 1.4
            c.beginPath(); c.moveTo(1.4, 10.6); c.lineTo(6.8, 5.2); c.stroke()
            c.lineWidth = 1
            c.beginPath(); c.moveTo(8.6, 0.8); c.lineTo(8.6, 5.4); c.moveTo(6.3, 3.1); c.lineTo(10.9, 3.1)
            c.moveTo(10, 7); c.lineTo(10, 10); c.moveTo(8.5, 8.5); c.lineTo(11.5, 8.5)
            c.moveTo(3.2, 1.4); c.lineTo(3.2, 4); c.moveTo(1.9, 2.7); c.lineTo(4.5, 2.7); c.stroke()
        } else if (kind === "tracker") {                       // a cross in a ring
            c.lineWidth = 1.1
            c.beginPath(); c.arc(6, 6, 3.6, 0, Math.PI * 2); c.stroke()
            c.beginPath(); c.moveTo(6, 0.5); c.lineTo(6, 4.4); c.moveTo(6, 7.6); c.lineTo(6, 11.5)
            c.moveTo(0.5, 6); c.lineTo(4.4, 6); c.moveTo(7.6, 6); c.lineTo(11.5, 6); c.stroke()
        } else if (/^track/.test(kind)) {                      // the Tracker's buttons
            var tri = function(x, d) { c.beginPath(); c.moveTo(x, 2); c.lineTo(x + d, 6); c.lineTo(x, 10); c.closePath(); c.fill() }
            if (kind === "trackForward") tri(3, 7)
            else if (kind === "trackReverse") tri(9, -7)
            else if (kind === "trackNext") { c.fillRect(1.5, 2, 1.6, 8); tri(4.5, 6) }
            else if (kind === "trackPrevious") { c.fillRect(8.9, 2, 1.6, 8); tri(7.5, -6) }
            else if (kind === "trackBoth") { tri(5, -5); tri(7, 5) }
            else c.fillRect(2.5, 2.5, 7, 7)
        } else if (kind === "modeLum") {                       // half filled circle
            c.lineWidth = 1.1
            c.beginPath(); c.arc(6, 6, 4.8, 0, Math.PI * 2); c.stroke()
            c.beginPath(); c.arc(6, 6, 4.8, -Math.PI / 2, Math.PI / 2); c.closePath(); c.fill()
        } else if (kind === "mode3d") {                        // a small grid cube
            c.lineWidth = 0.9
            c.beginPath(); c.moveTo(6, 1); c.lineTo(11, 3.5); c.lineTo(11, 8.5); c.lineTo(6, 11); c.lineTo(1, 8.5); c.lineTo(1, 3.5); c.closePath()
            c.moveTo(1, 3.5); c.lineTo(6, 6); c.lineTo(11, 3.5); c.moveTo(6, 6); c.lineTo(6, 11)
            c.moveTo(3.5, 2.2); c.lineTo(8.5, 4.7); c.moveTo(8.5, 2.2); c.lineTo(3.5, 4.7); c.stroke()
        } else if (kind === "pointBlack" || kind === "pointWhite") {   // a cross, a black / white dot at its lower right
            c.lineWidth = 1.1
            c.beginPath(); c.moveTo(5, 0.5); c.lineTo(5, 3.8); c.moveTo(5, 6.2); c.lineTo(5, 9.5)
            c.moveTo(0.5, 5); c.lineTo(3.8, 5); c.moveTo(6.2, 5); c.lineTo(9.5, 5); c.stroke()
            c.beginPath(); c.arc(9.2, 9.2, 2.1, 0, Math.PI * 2)
            c.fillStyle = kind === "pointBlack" ? "#000000" : "#ffffff"; c.fill()
            if (kind === "pointBlack") { c.lineWidth = 0.4; c.strokeStyle = "#6a6e74"; c.stroke() }
        } else if (kind === "bars") {                          // four sliders
            var bh = [[1.6, 6.5], [4.5, 4.5], [7.4, 7.5], [10.3, 5.5]]
            c.lineWidth = 1
            for (var bi = 0; bi < 4; bi++) {
                c.globalAlpha = 0.5; c.beginPath(); c.moveTo(bh[bi][0], 1); c.lineTo(bh[bi][0], 11); c.stroke()
                c.globalAlpha = 1; c.fillRect(bh[bi][0] - 0.9, bh[bi][1], 1.8, 11 - bh[bi][1])
            }
        } else if (kind === "resetAll") {                      // an arrow turning back, a plus in it
            c.lineWidth = 1.1
            c.beginPath(); c.arc(6.3, 6, 4.6, -Math.PI * 0.8, Math.PI * 0.8); c.stroke()
            c.beginPath(); c.moveTo(1.2, 0.9); c.lineTo(2.2, 4); c.lineTo(5.2, 3.2); c.stroke()
            c.beginPath(); c.moveTo(6.3, 4); c.lineTo(6.3, 8); c.moveTo(4.3, 6); c.lineTo(8.3, 6); c.stroke()
        } else if (kind === "autoBalance") {                   // an A in a circle
            c.lineWidth = 1.1
            c.beginPath(); c.arc(6, 6, 5.2, 0, Math.PI * 2); c.stroke()
            c.beginPath(); c.moveTo(3.9, 8.6); c.lineTo(6, 3.2); c.lineTo(8.1, 8.6); c.moveTo(4.7, 6.9); c.lineTo(7.3, 6.9); c.stroke()
        } else if (kind === "menuArrow") {
            c.beginPath(); c.moveTo(3, 4.5); c.lineTo(9, 4.5); c.lineTo(6, 8); c.closePath(); c.fill()
        } else if (kind === "wbPicker") {                      // an eyedropper with a drop
            c.lineWidth = 1.3
            c.beginPath(); c.moveTo(3.2, 11); c.lineTo(8, 5.8); c.stroke()
            c.beginPath(); c.moveTo(6.6, 4.4); c.lineTo(9.4, 7.2); c.stroke()
            c.beginPath(); c.arc(9.8, 3.6, 1.7, 0, Math.PI * 2); c.fill()
            c.beginPath(); c.moveTo(2.6, 1); c.quadraticCurveTo(4.6, 3.6, 2.6, 5); c.quadraticCurveTo(0.6, 3.6, 2.6, 1); c.fill()
        } else if (kind === "key") {                           // a matte: half checker square + a dot
            c.lineWidth = 1.1
            c.strokeRect(1.5, 1.5, 9, 9)
            c.globalAlpha = 0.55
            for (var ky = 0; ky < 3; ky++) for (var kx = 0; kx < 2; kx++) if ((kx + ky) % 2 === 0) c.fillRect(1.5 + kx * 2.25, 1.5 + ky * 3, 2.25, 3)
            c.globalAlpha = 1
            c.beginPath(); c.arc(7, 6, 2.6, 0, Math.PI * 2); c.fill()
        } else if (kind === "keyframes") {                     // three diamonds, one over the other
            c.lineWidth = 0.9
            var kd = [[3.6, 0.45], [5.8, 0.7], [8, 1]]
            for (var kq = 0; kq < 3; kq++) {
                c.globalAlpha = kd[kq][1]
                c.beginPath(); c.moveTo(kd[kq][0] - 3.4, 6); c.lineTo(kd[kq][0], 2.6); c.lineTo(kd[kq][0] + 3.4, 6); c.lineTo(kd[kq][0], 9.4); c.closePath()
                if (kq === 2) c.fill()
                c.stroke()
            }
            c.globalAlpha = 1
        } else if (kind === "keyed") {                         // a diamond, half filled: a node with keyframes
            c.lineWidth = 1.1
            c.beginPath(); c.moveTo(6, 1.5); c.lineTo(10.5, 6); c.lineTo(6, 10.5); c.lineTo(1.5, 6); c.closePath(); c.stroke()
            c.beginPath(); c.moveTo(6, 1.5); c.lineTo(6, 10.5); c.lineTo(1.5, 6); c.closePath(); c.fill()
        } else if (kind === "scopes") {                        // axes with a waveform
            c.lineWidth = 1
            c.beginPath(); c.moveTo(1, 1); c.lineTo(1, 11); c.lineTo(11.5, 11); c.stroke()
            c.beginPath(); c.moveTo(2.5, 8); c.lineTo(4, 3); c.lineTo(5.5, 7); c.lineTo(7, 2.5); c.lineTo(8.5, 7); c.lineTo(9.5, 5); c.lineTo(11, 8.5); c.stroke()
        } else if (kind === "expand" || kind === "collapse") {  // four corners, outwards / inwards
            c.lineWidth = 1.2
            var ce = kind === "expand" ? [1.5, 4.5] : [4.5, 1.5]
            for (var cx = 0; cx < 2; cx++) for (var cy = 0; cy < 2; cy++) {
                var fx = function(v) { return cx ? 12 - v : v }, fy = function(v) { return cy ? 12 - v : v }
                c.beginPath(); c.moveTo(fx(ce[1]), fy(ce[0])); c.lineTo(fx(ce[0]), fy(ce[0])); c.lineTo(fx(ce[0]), fy(ce[1])); c.stroke()
            }
        } else if (kind === "lock" || kind === "unlock") {
            c.lineWidth = 1.1
            c.strokeRect(2, 5.5, 8, 5.5)
            c.beginPath()
            if (kind === "lock") { c.moveTo(3.8, 5.5); c.lineTo(3.8, 3.4); c.arc(6, 3.4, 2.2, Math.PI, 0); c.lineTo(8.2, 5.5) }
            else { c.moveTo(3.8, 3.8); c.lineTo(3.8, 3); c.arc(6, 3, 2.2, Math.PI, 0); c.lineTo(8.2, 5.5) }
            c.stroke()
        } else if (kind === "lut") {
            c.lineWidth = 1.2
            c.beginPath(); c.moveTo(6, 1); c.lineTo(11, 3.5); c.lineTo(11, 8.5); c.lineTo(6, 11); c.lineTo(1, 8.5); c.lineTo(1, 3.5); c.closePath()
            c.moveTo(1, 3.5); c.lineTo(6, 6); c.lineTo(11, 3.5); c.moveTo(6, 6); c.lineTo(6, 11); c.stroke()
        }
    }
}
