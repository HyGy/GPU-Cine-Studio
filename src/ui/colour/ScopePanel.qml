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
    property alias moreMenu: moreMenu

    color: "#15171a"
    border.color: "#1d1d1d"

    // the "..." menu's vectorscope options are remembered app-wide
    Component.onCompleted: {
        viewA.skinTone = String(Backend.getSetting("scopes/vectorSkinTone", false)) === "true"
        var tg = Number(Backend.getSetting("scopes/vectorTargets", 75))
        viewA.targets = tg === 100 ? 100 : 75
        Scopes.vectorZoom = Number(Backend.getSetting("scopes/vectorZoom", 1)) === 2 ? 2 : 1
    }
    Connections {
        target: viewA
        function onSkinToneChanged() { Backend.setSetting("scopes/vectorSkinTone", viewA.skinTone) }
        function onTargetsChanged() { Backend.setSetting("scopes/vectorTargets", viewA.targets) }
    }
    Connections {
        target: Scopes
        function onVectorZoomChanged() { Backend.setSetting("scopes/vectorZoom", Scopes.vectorZoom) }
    }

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
            // Resolve-like "..." settings menu (vectorscope options for now)
            ToolButton {
                id: moreBtn
                objectName: "scopeMoreButton"
                Layout.preferredWidth: 28
                Layout.preferredHeight: 24
                enabled: viewA.kind === "vectorscope"
                text: "\u2022\u2022\u2022"
                font.pixelSize: 10
                ToolTip.visible: hovered
                ToolTip.text: enabled ? "Vectorscope options" : "No options for this scope"
                onClicked: moreMenu.popup(moreBtn, 0, moreBtn.height)
                Menu {
                    id: moreMenu
                    objectName: "scopeMoreMenu"
                    MenuItem {
                        objectName: "scopeSkinTone"
                        text: "Show Skin Tone Indicator"
                        checkable: true
                        checked: viewA.skinTone
                        onTriggered: viewA.skinTone = checked
                    }
                    MenuItem {
                        objectName: "scopeZoom2x"
                        text: "2x Zoom"
                        checkable: true
                        checked: Scopes.vectorZoom === 2
                        onTriggered: Scopes.vectorZoom = checked ? 2 : 1
                    }
                    MenuSeparator {}
                    MenuItem {
                        objectName: "scopeTargets75"
                        text: "Color Bar Targets 75%"
                        checkable: true
                        checked: viewA.targets === 75
                        onTriggered: viewA.targets = 75
                    }
                    MenuItem {
                        objectName: "scopeTargets100"
                        text: "Color Bar Targets 100%"
                        checkable: true
                        checked: viewA.targets === 100
                        onTriggered: viewA.targets = 100
                    }
                }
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
