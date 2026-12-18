import QtQuick

// (kinds: wheels / primaries, curves, lut - more come with the palettes)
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
        } else if (kind === "curves") {                         // a grid with an S curve
            c.lineWidth = 0.8; c.globalAlpha = 0.6
            c.strokeRect(1, 1, 10, 10); c.beginPath(); c.moveTo(6, 1); c.lineTo(6, 11); c.moveTo(1, 6); c.lineTo(11, 6); c.stroke()
            c.globalAlpha = 1; c.lineWidth = 1.5
            c.beginPath(); c.moveTo(1, 11); c.bezierCurveTo(5, 11, 7, 1, 11, 1); c.stroke()
        } else if (kind === "lut") {
            c.lineWidth = 1.2
            c.beginPath(); c.moveTo(6, 1); c.lineTo(11, 3.5); c.lineTo(11, 8.5); c.lineTo(6, 11); c.lineTo(1, 8.5); c.lineTo(1, 3.5); c.closePath()
            c.moveTo(1, 3.5); c.lineTo(6, 6); c.lineTo(11, 3.5); c.moveTo(6, 6); c.lineTo(6, 11); c.stroke()
        }
    }
}
