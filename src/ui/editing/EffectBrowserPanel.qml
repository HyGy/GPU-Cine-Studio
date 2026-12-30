import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "../components"
import "../components/PictureEffects.js" as PE

// The effects as cards with a picture (EffectCard.qml) in a CardBrowser. A plain click on a card does nothing; an effect (with sensible default params)
// is added to the selected clip(s) by its "+", or by dragging the card onto a clip.
Rectangle {
    id: root

    SplitView.minimumWidth: 220
    SplitView.preferredWidth: 280
    color: palette.window
    border.color: "#1d1d1d"
    border.width: 1

    property string selectedClipId: ""
    property var timelinePanel: null
    // Reparent target for the drag-to-timeline ghost -
    // must be an ancestor the list's own clip:true won't clip.
    property var workspaceRoot: null

    // Every preset carries mediaType: "video" or "audio" - which track
    // type (timeline.getTrackType(trackId)) it's allowed to land on.
    // Every registry entry in ClipEffects.cpp is inherently one or the
    // other (a video top-effect/GstFramePositioner property simply
    // doesn't exist on an audio track's GESAudioUriSource, and vice
    // versa for "volume") - dropping/applying the wrong type wouldn't
    // silently do nothing, it would fail inside GES. Enforced in both
    // the drag-drop path (TimelineClip.qml's DropArea) and the "+"/
    // selection path (TimelinePanel.applyPresetToClips() filters its
    // target list by this).
    //
    // This is the catalogue as the AI tools see it (see below); the panel shows it
    // by `sections` instead.
    readonly property var categories: [
        { name: "Video Effects", items: [
            { group: "Color", type: "colorbalance", name: "Color Balance", mediaType: "video",
              params: { brightness: 0.0, contrast: 1.0, hue: 0.0, saturation: 1.0 } },
            { group: "Color", type: "gamma", name: "Gamma", mediaType: "video",
              params: { gamma: 1.0 } },
            { group: "Color", type: "lut3d", name: "3D LUT (GPU)", mediaType: "video",
              params: { "lut-file": "", intensity: 1.0 } },
            // Real frei0r brightness/contrast0r filters (via gst-plugins-
            // bad's frei0r wrapper + the frei0r-plugins system package -
            // see ClipEffects.cpp), same param names/semantics/range
            // (0-1, 0.5=no change) as Kdenlive's own UI.
            { group: "Color", type: "brightness", name: "Brightness", mediaType: "video",
              params: { brightness: 0.5 } },
            { group: "Color", type: "contrast", name: "Contrast", mediaType: "video",
              params: { contrast: 0.5 } },
            // GPU tonal curves (Photoshop/Lightroom-style) - see
            // ClipEffects.cpp's "curves" entry / gstglcurves.c. Identity
            // curve on all four channels (master + R/G/B) by default;
            // "curve-points" is a packed control-point STRING (its own
            // GStreamer property's native format, see gstglcurves.c's
            // property doc), not a per-key-numeric param like every
            // other preset here - edited via EffectCurveEditor.qml, not
            // a slider.
            { group: "Color", type: "curves", name: "Curves", mediaType: "video",
              params: { "curve-points": "m:0,0;1,1|r:0,0;1,1|g:0,0;1,1|b:0,0;1,1", intensity: 1.0 } },
            { group: "Compositing", type: "imageoverlay", name: "Image Overlay", mediaType: "video",
              params: { location: "", alpha: 1.0 } },
            { group: "Compositing", type: "colorkey", name: "Chroma Key: Advanced (Colour Selection)", mediaType: "video",
              // Real frei0r select0r params (via gst-plugins-bad's frei0r
              // wrapper + the frei0r-plugins system package - see
              // ClipEffects.cpp) - same names/semantics as Kdenlive's own
              // UI. Defaults: black target, RGB subspace, Ellipsoid shape,
              // inverted (key OUT the target colour, the common case).
              params: { "color-to-select-r": 0.0, "color-to-select-g": 0.0, "color-to-select-b": 0.0,
                         "invert-selection": true,
                         "selection-subspace": 0.0, "subspace-shape": 0.5, "edge-mode": 0.0,
                         "operation": 0.0,
                         "delta-r---a---hue": 0.2, "delta-g---b---chroma": 0.2, "delta-b---i---i": 0.2,
                         "slope": 0.0 } },
            { group: "Compositing", type: "transform", name: "Position and Zoom", mediaType: "video",
              params: { fposx: 0, fposy: 0, fwidth: 0, fheight: 0 } },
            { group: "Compositing", type: "fade", name: "Fade from/to Black", mediaType: "video",
              // "in"/"out" are durations in seconds, anchored to the
              // clip's own start/end respectively (0 = no fade on that
              // side) - see ClipEffects.cpp's applyFade().
              params: { "in": 1.0, "out": 1.0 } }
        ].concat(PE.list.slice().sort(function(a, b) { return (b.shape ? 1 : 0) - (a.shape ? 1 : 0) }).map(function(e) {       // (a colour node can have these too)
            return { group: e.shape ? "Compositing" : "Stylize", type: e.type, name: e.name, mediaType: "video", params: PE.defaults(e.type) }
        })) },
        { name: "Audio Effects", items: [
            // Linear amplitude multiplier (1.0=unity/no change), NOT
            // dB - see ClipEffects.cpp's "volume" registry entry.
            { type: "volume", name: "Volume", mediaType: "audio",
              params: { volume: 1.0 } },
            { type: "cleanvoice", name: "Clean Voice", mediaType: "audio",
              params: { strength: 100 } }
        ] }
    ]

    // The MCP read tool list_effect_types serves this catalog (EditCommands
    // keeps a copy; src/core/ai/TimelineQueries.cpp).
    Component.onCompleted: Edit.setEffectCatalog(root.categories)

    // ----- what the panel shows
    readonly property var presets: {                    // (the picture effects in their own list's order)
        var all = categories[0].items.concat(categories[1].items)
        return all.filter(function(p) { return !PE.find(p.type) })
            .concat(PE.list.map(function(e) { return all.filter(function(p) { return p.type === e.type })[0] }))
    }
    function sectionOf(preset) {
        if (preset.mediaType === "audio") return "Audio"
        var e = PE.find(preset.type)
        if (preset.type === "transform" || (e && e.shape)) return "Shape"
        return preset.group === "Color" ? "Colour" : preset.group
    }

    // What an un-targeted gesture (the "+" button) applies to -
    // the full multi-selection if there is one, else the single
    // selectedClipId. Safe to call even before TimelinePanel gains
    // selectedClipIds (multi-select) - the guard just falls through.
    function targetClipIds() {
        if (timelinePanel && timelinePanel.selectedClipIds && timelinePanel.selectedClipIds.length > 0)
            return timelinePanel.selectedClipIds.slice()
        return root.selectedClipId !== "" ? [root.selectedClipId] : []
    }

    function applyPreset(preset) {
        if (!timelinePanel) return
        timelinePanel.applyPresetToClips(preset, root.targetClipIds())
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 5
        spacing: 5

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            color: "#3d3d3d"
            Text {
                anchors.centerIn: parent
                text: "Effects"
                color: "white"
                font.pixelSize: 13
                font.bold: true
            }
        }

        CardBrowser {
            id: cards
            objectName: "effectBrowser"
            Layout.fillWidth: true
            Layout.fillHeight: true
            kind: "effect"
            settingsKey: "effects/favourites"
            sections: ["Colour", "Stylize", "Shape", "Compositing", "Audio"]
            sectionOf: root.sectionOf
            items: root.presets
            card: EffectCard {
                required property var modelData
                preset: modelData
                panel: root
                browser: cards
                width: cards.cardWidth
            }
        }
    }
}
