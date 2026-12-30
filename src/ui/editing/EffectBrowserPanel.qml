import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "../components"
import "../components/PictureEffects.js" as PE

// The effects as cards with a picture (EffectCard.qml), by category, with a search and
// favourites. A plain click on a card does nothing; an effect (with sensible default params)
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
              params: { volume: 1.0 } }
        ] }
    ]

    // The MCP read tool list_effect_types serves this catalog (EditCommands
    // keeps a copy; src/core/ai/TimelineQueries.cpp).
    Component.onCompleted: Edit.setEffectCatalog(root.categories)

    property string searchText: ""
    property string category: "All"

    // ----- what the column and the cards show
    readonly property var sections: ["Colour", "Stylize", "Shape", "Compositing", "Audio"]
    readonly property var presets: {                    // (the picture effects in their own list's order)
        var all = categories[0].items.concat(categories[1].items)
        return all.filter(function(p) { return !PE.find(p.type) })
            .concat(PE.list.map(function(e) { return all.filter(function(p) { return p.type === e.type })[0] }))
    }
    readonly property bool searching: searchText.trim() !== ""
    readonly property var shownSections: {              // [{ name, items }]
        var q = searchText.trim().toLowerCase()
        if (q === "" && category === "Favourites")
            return [{ name: category, items: presets.filter(function(p) { return isFavourite(p.type) }) }]
        return sections.filter(function(s) { return q !== "" || category === "All" || category === s }).map(function(s) {
            return { name: s, items: presets.filter(function(p) { return sectionOf(p) === s && p.name.toLowerCase().indexOf(q) !== -1 }) }
        }).filter(function(s) { return s.items.length > 0 })
    }

    function sectionOf(preset) {
        if (preset.mediaType === "audio") return "Audio"
        var e = PE.find(preset.type)
        if (preset.type === "transform" || (e && e.shape)) return "Shape"
        return preset.group === "Color" ? "Colour" : preset.group
    }

    // A search looks in all categories; choosing a category ends it.
    function showCategory(name) {
        searchField.clear()
        category = name
        flick.contentY = 0
    }

    // ----- favourites: effect types, in the app's settings
    property var favourites: Backend.getSetting("effects/favourites", "").split(",").filter(function(t) { return t !== "" })

    function isFavourite(type) { return favourites.indexOf(type) !== -1 }
    function toggleFavourite(type) {
        var list = isFavourite(type) ? favourites.filter(function(t) { return t !== type }) : favourites.concat([type])
        Backend.setSetting("effects/favourites", list.join(","))
        favourites = list
    }

    // ----- hook for a live preview (nothing listens yet): the pointer moves over a card,
    // position 0 (left edge) .. 1 (right edge); effectHoverLeft: it is not on that card any more
    signal effectHovered(var preset, real position)
    signal effectHoverLeft()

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

        TextField {
            id: searchField
            objectName: "effectSearch"
            Layout.fillWidth: true
            Layout.preferredHeight: 28
            placeholderText: "Search effects..."
            color: "white"
            font.pixelSize: 12
            onTextChanged: { root.searchText = text; flick.contentY = 0 }
            // Enter / Esc end typing (the filter text stays).
            onAccepted: Backend.shortcuts.releaseTextFocus()
            Keys.onEscapePressed: Backend.shortcuts.releaseTextFocus()
            background: Rectangle {
                color: "#2d2d2d"
                border.color: "#1d1d1d"
                radius: 3
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 5

            Column {
                Layout.preferredWidth: 76
                Layout.fillHeight: true

                Repeater {
                    model: ["All"].concat(root.sections, ["Favourites"])
                    delegate: Rectangle {
                        id: categoryRow
                        required property string modelData
                        readonly property bool current: modelData === (root.searching ? "All" : root.category)
                        objectName: "effectCategory_" + modelData
                        width: 76; height: 26
                        radius: 3
                        color: current ? "#4a4f55" : categoryArea.containsMouse ? "#3a3a3a" : "transparent"
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            x: 6
                            text: categoryRow.modelData
                            color: categoryRow.current ? "white" : "#b0b0b0"
                            font.pixelSize: 11
                        }
                        MouseArea {
                            id: categoryArea
                            anchors.fill: parent
                            hoverEnabled: true
                            onClicked: root.showCategory(categoryRow.modelData)
                        }
                    }
                }
            }

            Rectangle {
                Layout.preferredWidth: 1
                Layout.fillHeight: true
                color: "#1d1d1d"
            }

            Flickable {
                id: flick
                objectName: "effectList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentHeight: cards.height
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { }

                readonly property real room: width - 9          // (the scroll bar)
                readonly property int columns: Math.max(1, Math.floor((room + 4) / 88))
                readonly property real cardWidth: Math.floor((room - (columns - 1) * 4) / columns)

                ScrollWheel {
                    id: listWheel
                    acceptedModifiers: Qt.NoModifier
                    onWheel: function(event) {
                        flick.contentY = Math.max(0, Math.min(flick.contentHeight - flick.height, flick.contentY - listWheel.amount(event) / 2))
                    }
                }

                Column {
                    id: cards
                    spacing: 8

                    Repeater {
                        model: root.shownSections
                        delegate: Column {
                            id: section
                            required property var modelData
                            spacing: 4

                            Text {
                                visible: root.searching || root.category === "All"
                                text: section.modelData.name
                                color: "#cccccc"
                                font.pixelSize: 12
                                font.bold: true
                            }
                            Grid {
                                columns: flick.columns
                                spacing: 4
                                Repeater {
                                    model: section.modelData.items
                                    delegate: EffectCard {
                                        required property var modelData
                                        preset: modelData
                                        panel: root
                                        width: flick.cardWidth
                                    }
                                }
                            }
                        }
                    }
                    Text {
                        objectName: "effectsEmpty"
                        visible: root.shownSections.every(function(s) { return s.items.length === 0 })
                        width: flick.room
                        wrapMode: Text.Wrap
                        text: root.searching ? "No effect has this name." : "Click the star on an effect to keep it here."
                        color: "#999999"
                        font.pixelSize: 11
                    }
                }
            }
        }
    }
}
