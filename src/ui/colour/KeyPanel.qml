import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// Key palette (Resolve: Key - Node Key): Key Input / Key Output / Qualifier
// gain and offset of the selected corrector node, its "key" param through
// ColourStaticStore. Left: the node's key (white = the node works there), made
// by the grade element (ColourMatte); right: the fields.
Item {
    id: root
    property var store: null
    property string clipId: ""
    property string nodeId: ""

    readonly property var k: store && nodeId !== "" ? (store.revision, store.keyParams(clipId, nodeId)) : null
    readonly property bool narrow: width < 560
    function set(prop, v) { if (store && nodeId !== "") store.setKey(clipId, nodeId, prop, v) }

    component KField: ValueField {
        id: kf
        property string prop: ""
        property real def: 0
        objectName: "key_" + prop
        boxWidth: 64
        decimals: 3
        from: 0; to: prop.indexOf("Gain") >= 0 ? 2 : 1
        min: prop.indexOf("Offset") >= 0 ? -1 : prop === "inBlurHV" ? -100 : 0
        max: prop.indexOf("Gain") >= 0 ? 4 : prop.indexOf("Blur") >= 0 ? 100 : 1
        value: root.k ? root.k[prop] : def
        defaultValue: def
        onMoved: function(v) { root.set(kf.prop, v) }
        onTyped: function(v) { root.set(kf.prop, v) }
        onResetRequested: root.set(kf.prop, kf.def)
    }
    // Resolve's two small toggles: invert (a filled dot) and mask / matte (striped)
    component KToggle: Rectangle {
        id: kt
        property string prop: ""
        property bool striped: false
        readonly property bool on: root.k ? !!root.k[prop] : false
        objectName: "key_" + prop
        width: 24; height: 22; radius: 2
        color: on ? "#e8eaed" : "#2a2c30"
        border.color: "#6d7177"
        Rectangle { visible: !kt.striped; anchors.centerIn: parent; width: 10; height: 10; radius: 5; color: kt.on ? "#1a1a1a" : "#9aa0a6" }
        Column {
            visible: kt.striped
            anchors.centerIn: parent
            spacing: 1
            Repeater { model: 5; Rectangle { width: 14; height: 1; color: kt.on ? "#1a1a1a" : "#9aa0a6" } }
        }
        MouseArea { anchors.fill: parent; onClicked: root.set(kt.prop, !kt.on) }
        ToolTip.visible: tma.containsMouse
        ToolTip.text: kt.striped ? "Matte / Mask" : "Invert"
        MouseArea { id: tma; anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.NoButton }
    }
    component Section: ColumnLayout {
        id: sec
        property string title: ""
        property string invertProp: ""
        property string maskProp: ""
        default property alias content: grid.data
        Layout.fillWidth: true
        spacing: 4
        RowLayout {
            Layout.fillWidth: true
            Text { text: sec.title; color: "#e8eaed"; font.pixelSize: 13; Layout.fillWidth: true }
            KToggle { visible: sec.invertProp !== ""; prop: sec.invertProp }
            KToggle { visible: sec.maskProp !== ""; prop: sec.maskProp; striped: true }
        }
        GridLayout { id: grid; columns: 2; columnSpacing: 18; rowSpacing: 4; Layout.fillWidth: true }
    }

    GridLayout {
        anchors.fill: parent
        columns: root.narrow ? 1 : 2
        columnSpacing: 0; rowSpacing: 0

        // the node's key
        Rectangle {
            objectName: "keyPreview"
            Layout.fillWidth: true
            Layout.fillHeight: !root.narrow
            Layout.preferredHeight: root.narrow ? 90 : -1
            Layout.margins: 8
            color: "#000000"
            border.color: "#2a2d31"
            Image {
                objectName: "keyPreviewImage"
                anchors.fill: parent; anchors.margins: 1
                fillMode: Image.PreserveAspectFit
                cache: false
                visible: root.visible && root.nodeId !== "" && Matte.keyNode === root.nodeId
                source: visible ? "image://matte/key/" + Matte.keyRevision : ""
            }
        }

        Flickable {
            Layout.preferredWidth: root.narrow ? -1 : 300
            Layout.fillWidth: root.narrow
            Layout.fillHeight: true
            clip: true
            contentHeight: col.implicitHeight + 8
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            ColumnLayout {
                id: col
                x: 12
                width: parent.width - 24
                spacing: 6
                Section {
                    title: "Key Input"; invertProp: "inInvert"; maskProp: "inMask"
                    Layout.topMargin: 6
                    KField { label: "Gain"; prop: "inGain"; def: 1 }
                    KField { label: "Offset"; prop: "inOffset" }
                    KField { label: "Blur R."; prop: "inBlurR" }
                    KField { label: "Blur H/V"; prop: "inBlurHV" }
                }
                Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#55585d" }
                Section {
                    title: "Key Output"; invertProp: ""
                    KField { label: "Gain"; prop: "outGain"; def: 1 }
                    KField { label: "Offset"; prop: "outOffset" }
                }
                Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#55585d" }
                Section {
                    title: "Qualifier"; invertProp: "qualInvert"; maskProp: "qualMask"
                    KField { label: "Gain"; prop: "qualGain"; def: 1 }
                    KField { label: "Offset"; prop: "qualOffset" }
                }
            }
        }
    }
}
