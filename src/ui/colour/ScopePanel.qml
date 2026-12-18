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
    property alias viewB: viewB
    property bool twoUp: false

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
            Layout.preferredHeight: 22
            Text {
                text: "Scopes"
                color: "#9aa0a8"
                font.pixelSize: 12
                Layout.fillWidth: true
            }
            Button {
                id: upBtn
                objectName: "scopeTwoUpButton"
                text: root.twoUp ? "1-up" : "2-up"
                implicitHeight: 22
                implicitWidth: 54
                onClicked: root.twoUp = !root.twoUp
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            ScopeView {
                id: viewA
                objectName: "scopeViewA"
                kind: "waveform"
                Layout.fillWidth: true
                Layout.fillHeight: true
            }
            ScopeView {
                id: viewB
                objectName: "scopeViewB"
                kind: "vectorscope"
                visible: root.twoUp
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: root.twoUp ? 1 : 0
            }
        }
    }
}
