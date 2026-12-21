import QtQuick
import QtQuick.Controls
import "../components"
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
    property alias paradeMenu: paradeMenu

    // Resolve's parade settings menu (RGB / YRGB / YCbCr, Colorize, Extents, Parade, Graticule, reference levels)
    function resetParadeView() {
        Scopes.paradeMode = 0; Scopes.paradeColorize = true; Scopes.paradeExtents = false; Scopes.paradeLevel = 0.5
        viewA.gratLevel = 0.5; viewA.showRef = false; viewA.refLow = 0; viewA.refHigh = 1023
    }

    color: "#15171a"
    border.color: "#1d1d1d"

    // the "..." menu's vectorscope options are remembered app-wide
    Component.onCompleted: {
        viewA.skinTone = String(Backend.getSetting("scopes/vectorSkinTone", false)) === "true"
        var tg = Number(Backend.getSetting("scopes/vectorTargets", 75))
        viewA.targets = tg === 100 ? 100 : 75
        Scopes.vectorZoom = Number(Backend.getSetting("scopes/vectorZoom", 1)) === 2 ? 2 : 1
        Scopes.paradeMode = Number(Backend.getSetting("scopes/paradeMode", 0))
        Scopes.paradeColorize = String(Backend.getSetting("scopes/paradeColorize", true)) !== "false"
        Scopes.paradeExtents = String(Backend.getSetting("scopes/paradeExtents", false)) === "true"
        Scopes.paradeLevel = Number(Backend.getSetting("scopes/paradeLevel", 0.5))
        viewA.gratLevel = Number(Backend.getSetting("scopes/gratLevel", 0.5))
        viewA.showRef = String(Backend.getSetting("scopes/refShow", false)) === "true"
        viewA.refLow = Number(Backend.getSetting("scopes/refLow", 0))
        viewA.refHigh = Number(Backend.getSetting("scopes/refHigh", 1023))
    }
    Connections {
        target: viewA
        function onSkinToneChanged() { Backend.setSetting("scopes/vectorSkinTone", viewA.skinTone) }
        function onTargetsChanged() { Backend.setSetting("scopes/vectorTargets", viewA.targets) }
    }
    Connections {
        target: Scopes
        function onVectorZoomChanged() { Backend.setSetting("scopes/vectorZoom", Scopes.vectorZoom) }
        function onParadeOptionsChanged() {
            Backend.setSetting("scopes/paradeMode", Scopes.paradeMode)
            Backend.setSetting("scopes/paradeColorize", Scopes.paradeColorize)
            Backend.setSetting("scopes/paradeExtents", Scopes.paradeExtents)
            Backend.setSetting("scopes/paradeLevel", Scopes.paradeLevel)
        }
    }
    Connections {
        target: viewA
        function onGratLevelChanged() { Backend.setSetting("scopes/gratLevel", viewA.gratLevel) }
        function onShowRefChanged() { Backend.setSetting("scopes/refShow", viewA.showRef) }
        function onRefLowChanged() { Backend.setSetting("scopes/refLow", viewA.refLow) }
        function onRefHighChanged() { Backend.setSetting("scopes/refHigh", viewA.refHigh) }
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
            Text { text: "Brightness"; color: "#9aa0a8"; font.pixelSize: 11; visible: viewA.kind !== "parade" }
            Slider {
                id: brightSlider
                visible: viewA.kind !== "parade"
                objectName: "scopeBrightness"
                Layout.preferredWidth: 80
                Layout.preferredHeight: 22
                from: 0.25; to: 3; value: Scopes.brightness
                onMoved: Scopes.brightness = value
                WheelStep { }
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
            // parade settings (Resolve: the sliders icon next to the scope picker)
            ToolButton {
                id: paradeBtn
                objectName: "scopeParadeSettingsButton"
                visible: viewA.kind === "parade"
                Layout.preferredWidth: 28
                Layout.preferredHeight: 24
                ToolTip.visible: hovered
                ToolTip.text: "Parade settings"
                onClicked: paradeMenu.opened ? paradeMenu.close() : paradeMenu.open()
                contentItem: Item {
                    Repeater {
                        model: 3
                        delegate: Item {
                            required property int index
                            Rectangle { x: 6; y: 6 + index * 6; width: 16; height: 1; color: "#c4c8ce" }
                            Rectangle { x: 7 + (index * 7) % 11; y: 4 + index * 6; width: 4; height: 5; radius: 2; color: "#c4c8ce" }
                        }
                    }
                }
                Popup {
                    id: paradeMenu
                    objectName: "scopeParadeMenu"
                    x: paradeBtn.width - width
                    y: -height - 4
                    width: 280
                    padding: 10
                    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
                    background: Rectangle { color: "#26282c"; border.color: "#3a3d42"; radius: 3 }
                    component SunRow: RowLayout {
                        id: sr
                        property alias slider: sl
                        property string title: ""
                        spacing: 6
                        Text { text: "\u263C"; color: "#8c9096"; font.pixelSize: 12 }
                        Slider { id: sl; Layout.fillWidth: true; Layout.preferredHeight: 20; from: 0; to: 1; WheelStep { } }
                        Text { text: "\u2600"; color: "#8c9096"; font.pixelSize: 14 }
                    }
                    contentItem: ColumnLayout {
                        spacing: 6
                        RowLayout {
                            Layout.alignment: Qt.AlignHCenter
                            spacing: 0
                            Repeater {
                                model: ["RGB", "YRGB", "YCbCr"]
                                delegate: Button {
                                    required property int index
                                    required property string modelData
                                    objectName: "scopeParadeMode" + modelData
                                    text: modelData
                                    implicitWidth: 66
                                    implicitHeight: 24
                                    font.pixelSize: 11
                                    checkable: true
                                    checked: Scopes.paradeMode === index
                                    onClicked: Scopes.paradeMode = index
                                }
                            }
                        }
                        CheckBox {
                            objectName: "scopeParadeColorize"
                            text: "Colorize"
                            font.pixelSize: 12
                            checked: Scopes.paradeColorize
                            onToggled: Scopes.paradeColorize = checked
                        }
                        CheckBox {
                            objectName: "scopeParadeExtents"
                            text: "Extents"
                            font.pixelSize: 12
                            checked: Scopes.paradeExtents
                            onToggled: Scopes.paradeExtents = checked
                        }
                        Text { text: "Parade"; color: "#9aa0a8"; font.pixelSize: 11 }
                        SunRow {
                            Layout.fillWidth: true
                            slider.objectName: "scopeParadeLevel"
                            slider.value: Scopes.paradeLevel
                            slider.onMoved: Scopes.paradeLevel = slider.value
                        }
                        Text { text: "Graticule"; color: "#9aa0a8"; font.pixelSize: 11 }
                        SunRow {
                            Layout.fillWidth: true
                            slider.objectName: "scopeGraticuleLevel"
                            slider.value: viewA.gratLevel
                            slider.onMoved: viewA.gratLevel = slider.value
                        }
                        CheckBox {
                            objectName: "scopeShowRef"
                            text: "Show Reference Levels"
                            font.pixelSize: 12
                            checked: viewA.showRef
                            onToggled: viewA.showRef = checked
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "Low"; color: "#9aa0a8"; font.pixelSize: 11; Layout.preferredWidth: 34 }
                            Slider {
                                objectName: "scopeRefLowSlider"
                                Layout.fillWidth: true; Layout.preferredHeight: 20
                                from: 0; to: 1023; stepSize: 1
                                value: viewA.refLow
                                onMoved: viewA.refLow = Math.round(value)
                                WheelStep { }
                            }
                            TextField {
                                objectName: "scopeRefLowField"
                                Layout.preferredWidth: 56; implicitHeight: 24
                                font.pixelSize: 11
                                horizontalAlignment: TextInput.AlignHCenter
                                validator: IntValidator { bottom: 0; top: 1023 }
                                text: String(viewA.refLow)
                                onEditingFinished: viewA.refLow = Math.max(0, Math.min(1023, Number(text) || 0))
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "High"; color: "#9aa0a8"; font.pixelSize: 11; Layout.preferredWidth: 34 }
                            Slider {
                                objectName: "scopeRefHighSlider"
                                Layout.fillWidth: true; Layout.preferredHeight: 20
                                from: 0; to: 1023; stepSize: 1
                                value: viewA.refHigh
                                onMoved: viewA.refHigh = Math.round(value)
                                WheelStep { }
                            }
                            TextField {
                                objectName: "scopeRefHighField"
                                Layout.preferredWidth: 56; implicitHeight: 24
                                font.pixelSize: 11
                                horizontalAlignment: TextInput.AlignHCenter
                                validator: IntValidator { bottom: 0; top: 1023 }
                                text: String(viewA.refHigh)
                                onEditingFinished: viewA.refHigh = Math.max(0, Math.min(1023, Number(text) || 0))
                            }
                        }
                        Button {
                            objectName: "scopeParadeReset"
                            Layout.alignment: Qt.AlignHCenter
                            text: "Reset View"
                            font.pixelSize: 11
                            implicitHeight: 24
                            onClicked: root.resetParadeView()
                        }
                    }
                }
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
