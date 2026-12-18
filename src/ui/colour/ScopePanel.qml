import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// Scope area of the Colour tab: one scope, or two side by side (2-up).
// Drives ScopeEngine (active only while the tab is visible).
Rectangle {
    id: root

    property var timelineEngine: null
    property var timelinePanel: null
    property bool active: false
    property alias viewA: viewA
    property alias kindCombo: kindBox

    color: "#15171a"
    border.color: "#1d1d1d"

    Binding { target: Scopes; property: "engine"; value: root.timelineEngine }
    Binding { target: Scopes; property: "active"; value: root.active && root.visible }

    // A grade / effect edit re-renders the same frame: ask for a new read.
    Connections {
        target: root.timelinePanel
        function onEffectsRevisionChanged() { Scopes.touch() }
    }
    Connections {
        target: root.timelineEngine
        function onClipEffectParamSet() { Scopes.touch() }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 6
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 26
            Text { text: "Scopes"; color: "#9aa0a8"; font.pixelSize: 12; font.bold: true }
            Item { Layout.fillWidth: true }
            Text { text: "Brightness"; color: "#9aa0a8"; font.pixelSize: 11 }
            Slider {
                id: brightSlider
                objectName: "scopeBrightness"
                Layout.preferredWidth: 80
                Layout.preferredHeight: 22
                from: 0.25; to: 3; value: Scopes.brightness
                onMoved: Scopes.brightness = value
            }
            ComboBox {
                id: kindBox
                objectName: "scopeKindBox"
                Layout.preferredWidth: 150
                implicitHeight: 24
                font.pixelSize: 11
                model: viewA.kindNames
                currentIndex: Math.max(0, viewA.kinds.indexOf(viewA.kind))
                onActivated: viewA.kind = viewA.kinds[currentIndex]
            }
        }

        ScopeView {
            id: viewA
            objectName: "scopeViewA"
            kind: "parade"
            Layout.fillWidth: true
            Layout.fillHeight: true
        }
    }
}
