import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

Rectangle {
    id: trackHeader

    // Parent references
    property var tracks
    property var contentList
    property var timeline

    width: 150
    height: timeline ? timeline.trackHeight - 1 : 60
    color: headerColor
    border.color: "#18181b"
    border.width: 1
    clip: true

    readonly property bool isVideoTrack: model.type === "video"
    // Active track (TimelinePanel.activeTrackId): lighter header + accent bar.
    readonly property bool isActiveTrack: !!timeline && timeline.activeTrackId === model.trackId
    // Resolve: one even dark background for the whole header, a blue (video) /
    // green (audio) stripe on the left edge.
    readonly property color headerColor: isActiveTrack ? "#2b2b31" : "#212126"
    readonly property color typeColor: isVideoTrack ? "#43769f" : "#448f64"
    readonly property int clipCount: timeline && timeline.trackClipCount ? timeline.trackClipCount(model.trackId) : 0
    // Video rows carry "hidden" (eye), audio rows carry "muted" (speaker).
    // These are two independent flags on two independent track rows, which
    // is exactly what makes a linked A/V pair decouple: hiding V1 does not
    // touch A1's "muted", and muting A1 does not touch V1's "hidden".
    readonly property bool trackOff: isVideoTrack ? (model.hidden === true)
                                                  : (model.muted === true)

    Accessible.role: Accessible.Pane
    Accessible.name: "Track header " + model.trackId

    MouseArea {
        anchors.fill: parent
        onClicked: {
            if (contentList) contentList.currentIndex = index
            if (timeline) timeline.setActiveTrack(model.trackId)
        }
    }

    Column {
        anchors.fill: parent

        Item {
            width: parent.width
            height: 32

            // track label (Resolve: V1 / A1 in a dark red box)
            Rectangle {
                objectName: "trackLabel_" + model.trackId
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(34, labelText.implicitWidth + 14); height: 22; radius: 3
                color: "#48292b"
                border.color: "#963a34"
                Text {
                    id: labelText
                    anchors.centerIn: parent
                    text: model.trackId
                    color: "white"
                    font.pixelSize: 13
                }
            }

            // Lock toggle: nothing on a locked track can be edited.
            Item {
                id: lockButton
                objectName: "trackLock_" + model.trackId
                width: 28
                height: 28
                anchors.right: toggleButton.left
                anchors.rightMargin: 2
                anchors.verticalCenter: parent.verticalCenter

                Accessible.role: Accessible.CheckBox
                Accessible.name: "Lock track " + model.trackId
                Accessible.checked: model.locked === true

                Rectangle {
                    anchors.fill: parent
                    radius: 3
                    color: lockMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.12)
                         : model.locked === true ? Qt.rgba(1, 0.6, 0.2, 0.25) : "transparent"
                }

                Text {
                    anchors.centerIn: parent
                    text: model.locked === true ? "\u{1F512}" : "\u{1F513}"
                    font.pixelSize: 15
                    color: "#c8c8cc"
                    opacity: model.locked === true ? 1.0 : 0.45
                }

                MouseArea {
                    id: lockMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: if (timeline) timeline.setTrackLocked(model.trackId, model.locked !== true)
                }

                ToolTip.visible: lockMouse.containsMouse
                ToolTip.delay: 600
                ToolTip.text: model.locked === true ? "Unlock this track (and the tracks linked to it)"
                                                    : "Lock this track against editing (and the tracks linked to it)"
            }

            // Hide (video) / mute (audio) toggle.
            Item {
                id: toggleButton
                width: 28
                height: 28
                anchors.right: parent.right
                anchors.rightMargin: 6
                anchors.verticalCenter: parent.verticalCenter

                Accessible.role: Accessible.CheckBox
                Accessible.name: (trackHeader.isVideoTrack ? "Hide video track "
                                                           : "Mute audio track ") + model.trackId
                Accessible.checked: trackHeader.trackOff

                Rectangle {
                    anchors.fill: parent
                    radius: 3
                    color: toggleMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.12) : "transparent"
                }

                Text {
                    id: toggleGlyph
                    anchors.centerIn: parent
                    // Eye for video rows, speaker for audio rows. The
                    // "off" state is drawn as the same glyph dimmed with a
                    // slash through it (below) rather than a different
                    // glyph, so the two states line up pixel-for-pixel and
                    // the row doesn't visually jump when toggled.
                    text: trackHeader.isVideoTrack ? "\u{1F441}" : "\u{1F50A}"
                    font.pixelSize: 16
                    color: "#c8c8cc"
                    opacity: trackHeader.trackOff ? 0.45 : 1.0
                }

                // Diagonal "disabled" slash, shown only when off.
                Rectangle {
                    visible: trackHeader.trackOff
                    anchors.centerIn: parent
                    width: 22
                    height: 2
                    radius: 1
                    rotation: -45
                    color: "#ff5555"
                }

                MouseArea {
                    id: toggleMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: {
                        if (!timeline) return
                        if (trackHeader.isVideoTrack)
                            timeline.setTrackHidden(index, !trackHeader.trackOff)
                        else
                            timeline.setTrackMuted(index, !trackHeader.trackOff)
                    }
                }

                ToolTip.visible: toggleMouse.containsMouse
                ToolTip.delay: 600
                ToolTip.text: trackHeader.isVideoTrack
                    ? (trackHeader.trackOff ? "Show this video track"
                                            : "Hide this video track (its linked audio keeps playing)")
                    : (trackHeader.trackOff ? "Unmute this audio track"
                                            : "Mute this audio track (its linked video stays visible)")
            }
        }

        Rectangle { width: parent.width; height: 1; color: "#18181b" }

        // track name: an editable field (looks like one: dark box, frame; blue frame while editing);
        // a small track keeps only the label row
        Item {
            width: parent.width
            height: 34
            visible: trackHeader.height >= 32 + 1 + 34
            Rectangle {
                id: nameBox
                objectName: "trackNameField_" + model.trackId
                x: 10; y: 6
                width: parent.width - 20; height: 24
                radius: 3
                color: nameInput.activeFocus ? "#141417" : "#1a1a1e"
                border.color: nameInput.activeFocus ? "#3daee9" : (nameHover.containsMouse ? "#55555c" : "#38383e")
                border.width: 1
                MouseArea { id: nameHover; anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.NoButton }

            TextInput {
                id: nameInput
                anchors.fill: parent
                anchors.leftMargin: 6
                anchors.rightMargin: 6
                verticalAlignment: TextInput.AlignVCenter
                clip: true
                text: model.name || model.trackId
                color: "white"
                font.pixelSize: 13
                selectByMouse: true
                onActiveFocusChanged: if (activeFocus && timeline) timeline.setActiveTrack(model.trackId)
                // Enter commits (editingFinished) and ends editing; Esc
                // restores the shown name and ends editing.
                onAccepted: Backend.shortcuts.releaseTextFocus()
                Keys.onEscapePressed: {
                    text = model.name || model.trackId
                    Backend.shortcuts.releaseTextFocus()
                }
                onEditingFinished: {
                    if (!tracks) return
                    // Focus loss with no change. The field shows the track id
                    // when the track has no name - leaving it unchanged must
                    // not "rename" the track to its own id.
                    if (text === (model.name || "") || (!model.name && text === model.trackId)) return
                    if (timeline) timeline.beginUndoableEdit()
                    tracks.setProperty(index, "name", text)
                    if (timeline) timeline.commitUndoableEdit("Rename track")
                }
            }
            }
        }

        // number of clips on the track (Resolve: "2 Clips")
        Text {
            objectName: "trackClipCount_" + model.trackId
            x: 12
            height: 20
            verticalAlignment: Text.AlignVCenter
            text: trackHeader.clipCount + (trackHeader.clipCount === 1 ? " Clip" : " Clips")
            color: "#929292"
            font.pixelSize: 12
            visible: trackHeader.height >= 32 + 1 + 34 + 20
        }
    }

    // track type stripe on the left edge (blue video / green audio)
    Rectangle {
        x: 0; y: 0
        width: 4
        height: parent.height
        color: trackHeader.typeColor
    }

    // Active-track marker: accent bar right of the type stripe.
    Rectangle {
        visible: trackHeader.isActiveTrack
        x: 4
        y: 0
        width: 3
        height: parent.height
        color: "#3daee9"
    }
}
