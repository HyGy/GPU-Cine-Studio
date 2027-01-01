import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// The Stabilisation tab under Logging's Clip Monitor: the recording that is loaded there, made steady
// as a whole or from In to Out. Every try is a version of its own, so a worse one can be left.
// Only the looks so far: the values can be moved, nothing is measured or drawn with them.
Item {
    id: root
    property string file: ""                // "" = nothing that can be made steady is loaded
    property string why: ""                 // then: the reason
    property string itemId: ""              // the file in the bin, whose In and Out count
    property real seconds: 0
    property int pictureWidth: 0
    property int pictureHeight: 0
    // The camera: what the file says; one chosen by hand counts for all recordings of the same camera and size.
    property int cameraNotes: 0
    readonly property string cameraModel: { cameraNotes; return file !== "" ? Cameras.modelOf(file) : "" }
    readonly property string cameraKey: "stabilise/cameras/" + (cameraModel || "unknown").replace(/[^A-Za-z0-9]+/g, "-") + "-" + pictureWidth + "x" + pictureHeight
    readonly property string pickedCamera: { cameraNotes; return String(Backend.getSetting(cameraKey, "")) }
    readonly property string foundCamera: cameraModel !== "" ? Cameras.match(cameraModel, pictureWidth, pictureHeight, fps).id || "" : ""
    readonly property string camera: pickedCamera || foundCamera        // Cameras.camera(), "" = not known
    Connections { target: Cameras; function onModelRead(path) { if (path === root.file) root.cameraNotes++ } }
    property real fps: 25
    property real milliseconds: 0           // where the monitor is
    signal seekRequested(real s)
    signal modelsRequested()

    readonly property real frame: 1 / Math.max(1, fps)
    // what is stabilised: "" = the whole clip, else one of its parts kept from In to Out
    property string range: ""
    property int binNotes: 0
    Connections { target: Backend.projectBinModel; function onTimelineClipsSynced() { root.binNotes++ } }
    readonly property var kept: { binNotes; return itemId ? Backend.projectBinModel.keptParts(itemId) : [] }
    readonly property var ranges: [""].concat(kept.map(function(p) { return p.id }))
    readonly property var part: kept.filter(function(p) { return p.id === range })[0] || null
    function clock(s) { return Math.floor(s / 60) + ":" + (s % 60 < 9.95 ? "0" : "") + (s % 60).toFixed(1) }
    readonly property real from: part ? part.off : 0
    readonly property real to: part ? part.off + part.len : seconds

    // ---- what can be set: first what works on every recording, then what needs something to hold on to
    readonly property var always: [
        { id: "smoothing", name: "Smoothing", from: 0.1, to: 3, start: 0.8, unit: "s", tip: "How long a movement of the camera must last to stay. More: calmer, but curves are followed later" },
        { id: "zoom", name: "Zoom", from: 1, to: 2, start: 1.4, unit: "x", tip: "How much of the edge may be cut off to have room for the correction" }
    ]
    readonly property var extras: [
        { id: "bounce", name: "Road bounce", from: 0, to: 100, start: 50, unit: "%", tip: "Takes out how much the camera itself is thrown up and down" },
        { id: "near", name: "Near things", from: 0, to: 100, start: 50, unit: "%", tip: "Near things are moved on their own. Too much bends bushes and slopes" },
        { id: "hills", name: "Hold the hills", from: 0, to: 100, start: 100, unit: "%", tip: "Keeps the far hills still. Does nothing where there are none" },
        { id: "sky", name: "Calm the sky", from: 0, to: 100, start: 100, unit: "%", tip: "Takes out the flicker of clouds and far hills" }
    ]
    readonly property var parts: [
        { name: "Sky", colour: "#4a9eff" }, { name: "Road", colour: "#f0b030" }, { name: "Vehicle or person", colour: "#ff6a5e" },
        { name: "Everything else, by distance", colour: "#4cd06c" }
    ]
    property var values: start()
    property var off: ({})                  // extras that are switched off
    function start() { var v = {}; always.concat(extras).forEach(function(s) { v[s.id] = s.start }); return v }
    function set(id, v) { var n = Object.assign({}, values); n[id] = v; values = n }
    function turn(id, on) { var n = Object.assign({}, off); n[id] = !on; off = n }

    component Small: Button { implicitHeight: 24; font.pixelSize: 11 }
    component Choice: ComboBox {
        id: box
        property var names: []
        implicitHeight: 24
        font.pixelSize: 11
        model: names
        delegate: ItemDelegate {
            required property string modelData
            required property int index
            width: ListView.view ? ListView.view.width : 200
            height: 26
            highlighted: box.highlightedIndex === index
            contentItem: Text { text: modelData; color: "white"; font.pixelSize: 11 }
        }
    }
    // one value with its slider; always two beside each other, where they do not fit even at their shortest the field scrolls
    readonly property int shortest: 2 * 250 + 6
    readonly property int valueWidth: Math.max(250, Math.min(330, Math.floor((col.width - 6) / 2)))
    component Head: Text { color: "#8a8f96"; font.pixelSize: 11; font.bold: true }
    component Value: RowLayout {
        id: line
        property var setting: ({ id: "", name: "", from: 0, to: 1, start: 0, unit: "", tip: "" })
        property bool extra: false
        readonly property bool on: !root.off[setting.id]
        readonly property int decimals: setting.to > 10 ? 0 : 2
        readonly property real value: root.values[setting.id]
        function put(v) { if (!isNaN(v)) root.set(setting.id, Math.max(setting.from, Math.min(setting.to, v))) }
        width: root.valueWidth
        spacing: 6
        CheckBox {
            visible: line.extra
            objectName: "stabOn_" + line.setting.id
            implicitHeight: 20; implicitWidth: 20; padding: 0
            checked: line.on
            onToggled: root.turn(line.setting.id, checked)
            Accessible.name: line.setting.name
        }
        Text {
            Layout.preferredWidth: line.extra ? 84 : 110
            text: line.setting.name
            color: line.on ? "#dfe2e5" : "#7c8188"; font.pixelSize: 11; elide: Text.ElideRight
            HoverHandler { id: over }
            ToolTip.visible: over.hovered; ToolTip.delay: 500; ToolTip.text: line.setting.tip
        }
        Slider {
            objectName: "stabSlider_" + line.setting.id
            Layout.fillWidth: true
            implicitHeight: 20
            enabled: line.on
            from: line.setting.from; to: line.setting.to
            value: line.value
            onMoved: line.put(value)
        }
        TextField {
            id: field
            objectName: "stabValue_" + line.setting.id
            implicitWidth: 52; implicitHeight: 20
            padding: 0; leftPadding: 4; rightPadding: 4
            enabled: line.on
            font.pixelSize: 11
            horizontalAlignment: Text.AlignRight
            selectByMouse: true
            validator: RegularExpressionValidator { regularExpression: /[0-9]*[.,]?[0-9]*/ }      // (a point or a comma, whatever the language of the computer)
            readonly property string shown: line.value.toFixed(line.decimals)
            onShownChanged: text = shown
            Component.onCompleted: text = shown
            onEditingFinished: { line.put(parseFloat(text.replace(",", "."))); text = shown }
        }
        Text { Layout.preferredWidth: 12; text: line.setting.unit; color: "#8a8f96"; font.pixelSize: 11 }
    }

    Text {
        objectName: "stabWhy"
        visible: root.file === ""
        anchors.centerIn: parent
        width: parent.width - 20
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        text: root.why
        color: "#8a8f96"; font.pixelSize: 12
    }

    RowLayout {
        anchors.fill: parent
        visible: root.file !== ""
        spacing: 10

        // ---- the tries of this recording
        ColumnLayout {
            Layout.fillHeight: true
            Layout.preferredWidth: Math.max(150, Math.min(230, root.width * 0.28))
            Layout.maximumWidth: Layout.preferredWidth
            spacing: 5
            Head { text: "Versions" }
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 38
                radius: 3
                color: "#2f4a63"; border.color: "#3daee9"
                Column {
                    x: 8; anchors.verticalCenter: parent.verticalCenter; width: parent.width - 16
                    Text { width: parent.width; text: "Original"; color: "white"; font.pixelSize: 12; elide: Text.ElideRight }
                    Text { width: parent.width; text: "as it was recorded"; color: "#aeb3b9"; font.pixelSize: 10; elide: Text.ElideRight }
                }
            }
            Text {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: "Every try will be listed here, yours and the AI's, each with its values. Click one to see it in the monitor."
                color: "#8a8f96"; font.pixelSize: 11
            }
            Item { Layout.fillHeight: true }
        }

        Flickable {
            id: flick
            objectName: "stabScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: col.width
            contentHeight: col.implicitHeight + (sideways.visible ? 12 : 0)
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { id: bar }
            ScrollBar.horizontal: ScrollBar { id: sideways; objectName: "stabSideways"; visible: root.shortest > flick.width - 12 }
            ColumnLayout {
                id: col
                width: Math.max(root.shortest, flick.width - 12)
                spacing: 6
                Text {
                    objectName: "stabNote"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: "Only the looks of this tab are here so far: nothing is stabilised yet."
                    color: "#e8b04a"; font.pixelSize: 11
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 4
                    Choice {
                        objectName: "stabRange"
                        width: 190
                        names: ["Whole clip"].concat(root.kept.map(function(p) { return p.name + "  " + root.clock(p.off) + " \u2013 " + root.clock(p.off + p.len) }))
                        currentIndex: Math.max(0, root.ranges.indexOf(root.range))
                        onActivated: function(i) {
                            root.range = root.ranges[i]
                            currentIndex = Qt.binding(function() { return Math.max(0, root.ranges.indexOf(root.range)) })
                            if (root.part) root.seekRequested(root.part.off)
                        }
                        ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500; ToolTip.text: "What is stabilised: the whole clip or a part of it. For a new part set In and Out under the picture and press [+]"
                    }
                    Choice {
                        objectName: "stabMount"
                        width: 150
                        names: ["Mount: Automatic", "On a vehicle", "On the body", "In the hand"]
                        ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500; ToolTip.text: "How the camera was fastened: it decides what counts as shaking"
                    }
                    CameraChoice {
                        objectName: "stabCamera"
                        width: 190
                        camera: root.camera
                        pictureWidth: root.pictureWidth; pictureHeight: root.pictureHeight
                        model: root.cameraModel
                        byHand: root.pickedCamera !== ""
                        onPicked: function(id) { Backend.setSetting(root.cameraKey, id); root.cameraNotes++ }
                    }
                    Small { objectName: "stabStart"; text: "Stabilise"; enabled: false }
                    Small { objectName: "stabModels"; text: "Models..."; onClicked: root.modelsRequested()
                            ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Settings > AI > Models: download, check and delete" }
                }
                Text {
                    objectName: "stabLength"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: Math.max(0, root.to - root.from).toFixed(1) + " s, " + Math.max(0, Math.round((root.to - root.from) / root.frame)) + " frames"
                    color: "#aeb3b9"; font.pixelSize: 11
                }
                // the recording; the bracket: the chosen part. Later also the places it is not sure about
                Rectangle {
                    id: strip
                    objectName: "stabStrip"
                    Layout.fillWidth: true
                    implicitHeight: 22
                    color: "#1a1c1f"; border.color: "#35383d"
                    function px(s) { return 1 + Math.max(0, Math.min(1, s / Math.max(0.001, root.seconds))) * (width - 2) }
                    Rectangle { visible: !!root.part; x: strip.px(root.from); width: Math.max(2, strip.px(root.to) - x); y: 1; height: parent.height - 2; color: "#40f0b030"; border.color: "#f0b030" }
                    Rectangle { x: strip.px(root.milliseconds / 1000); y: 1; width: 1; height: parent.height - 2; color: "#ff5a4a" }
                    MouseArea {
                        anchors.fill: parent
                        function go(x) { root.seekRequested(Math.max(0, Math.min(1, x / width)) * root.seconds) }
                        onPressed: function(e) { go(e.x) }
                        onPositionChanged: function(e) { if (pressed) go(e.x) }
                    }
                }
                Grid {
                    columns: 2
                    spacing: 6
                    Repeater { model: root.always; delegate: Value { required property var modelData; setting: modelData } }
                }
                Head { Layout.topMargin: 4; text: "Extras: only where the picture gives something to hold on to" }
                Grid {
                    columns: 2
                    spacing: 6
                    Repeater { model: root.extras; delegate: Value { required property var modelData; setting: modelData; extra: true } }
                }
                Head { Layout.topMargin: 4; text: "Parts of the picture" }
                Flow {
                    Layout.fillWidth: true
                    spacing: 4
                    Repeater {
                        model: root.parts
                        delegate: Rectangle {
                            required property var modelData
                            width: partName.implicitWidth + 28; height: 22; radius: 3
                            color: "#2d3035"; border.color: "#46494e"
                            Rectangle { x: 7; anchors.verticalCenter: parent.verticalCenter; width: 9; height: 9; radius: 5; color: modelData.colour }
                            Text { id: partName; x: 21; anchors.verticalCenter: parent.verticalCenter; text: modelData.name; color: "#dfe2e5"; font.pixelSize: 11 }
                        }
                    }
                }
                Text {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: "Found by themselves and shown in these colours over the monitor's picture; a click will correct them."
                    color: "#8a8f96"; font.pixelSize: 11
                }
            }
        }
    }
}
