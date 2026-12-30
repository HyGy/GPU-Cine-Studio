.pragma library
// The effects both the Effects tab and a colour node can have (the engine's
// table: src/core/gl/gstgradefxcommon.h; the ranges: EffectParamInfo.cpp).
// Lengths follow the picture's height, every number is 0..100 unless its range says else;
// a param whose default is true / false is a switch.
var list = [
    { type: "blur", name: "Blur", params: [["strength", "Strength", 10], ["direction", "Direction", 0]] },
    { type: "mosaic", name: "Mosaic", params: [["size", "Size", 20]] },
    { type: "sharpen", name: "Sharpen", params: [["amount", "Amount", 30], ["radius", "Radius", 20], ["threshold", "Threshold", 0]] },
    { type: "glow", name: "Glow", params: [["amount", "Amount", 50], ["threshold", "Threshold", 70], ["radius", "Radius", 40]] },
    { type: "vignette", name: "Vignette", params: [["amount", "Amount", 50], ["size", "Size", 70], ["softness", "Softness", 60]] },
    { type: "grain", name: "Film Grain", params: [["amount", "Amount", 25], ["size", "Size", 20], ["colour", "Colour", 0]] },
    // these change the picture's shape: as effects of a clip they run last, after its grade
    { type: "crop", name: "Crop", shape: true, params: [["left", "Left", 0], ["right", "Right", 0], ["top", "Top", 0], ["bottom", "Bottom", 0], ["softness", "Softness", 0]] },
    { type: "flip", name: "Flip", shape: true, params: [["horizontal", "Horizontal", true], ["vertical", "Vertical", false]] },
    { type: "rotate", name: "Rotate", shape: true, params: [["angle", "Angle", 0], ["fill", "No empty corners", false]] }
]

function find(type) {
    for (var i = 0; i < list.length; i++) if (list[i].type === type) return list[i]
    return null
}
function name(type) { var e = find(type); return e ? e.name : type }
function params(type) { var e = find(type); return e ? e.params : [] }
function defaults(type) {
    var o = {}
    params(type).forEach(function(p) { o[p[0]] = p[2] })
    return o
}
function label(type, param) {
    var p = params(type).filter(function(x) { return x[0] === param })
    return p.length ? p[0][1] : ""
}
