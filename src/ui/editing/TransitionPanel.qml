import QtQuick
import QtQuick.Controls
import "../components"
import QtQuick.Layouts

// Transition tab beside the Clip Monitor: edits the
// transition selected on the timeline (TimelinePanel.selectedTransitionId).
// Everything goes through TimelinePanel's id-based entry points
// (setTransitionTypeById / setTransitionDurationById / removeTransitionById),
// so each change is one undoable edit exactly like the drag-resize handles.
// The text fields are TextFields, so ShortcutManager's text-editing guard
// keeps global shortcuts quiet while typing; Enter/Esc hand focus back.
Item {
    id: panel
    property var timelinePanel: null
    property var workspace: null

    readonly property string transId: timelinePanel ? timelinePanel.selectedTransitionId : ""
    // null = nothing selected / selected transition no longer exists.
    readonly property var info: {
        if (!timelinePanel || transId === "") return null
        var _ = timelinePanel.transitionRevision
        return timelinePanel.transitionInfo(transId)
    }
    readonly property real fps: { var _ = info; return timelinePanel ? timelinePanel.projectFps() : 30 }
    readonly property bool busy: secField.activeFocus || frameField.activeFocus

    function returnFocus() { if (panel.workspace) panel.workspace.releaseTextFocus() }

    // Title: the actual type's label (Iris Wipe, ...); audio is always Crossfade.
    function kindName() {
        if (!info) return ""
        if (!info.isVideo) return "Crossfade"
        var list = timelinePanel.availableTransitionTypes
        var want = info.type === "dissolve" ? "crossfade" : info.type
        for (var i = 0; i < list.length; i++)
            if (list[i].nick === want) return list[i].label
        return want
    }
    // TimelineEngine defers a clip-list rebuild while the pipeline is PLAYING
    // (teardown during playback crashes GES), so a type/duration change made
    // during playback would not show until the user stops. Pause first; the
    // deferred list is applied as soon as the pause settles.
    function pauseIfPlaying() {
        var e = timelinePanel ? timelinePanel.timelineEngine : null
        if (e && e.playing) e.pause()
    }

    // ("dissolve", the default video type name, is GES's "crossfade")
    readonly property string currentType: info === null ? "" : info.type === "dissolve" ? "crossfade" : info.type
    readonly property bool locked: info !== null && timelinePanel.lockedClipIds.has(transId)

    // ----- the cards
    readonly property var types: (timelinePanel ? timelinePanel.availableTransitionTypes : []).map(function(t) { return { type: t.nick, name: t.label } })
    readonly property var typesOf: ({
        "Dissolve": ["crossfade"],
        "Box": ["box-wipe-br", "box-wipe-bl", "box-wipe-rc"],
        "Doors": ["barndoor-v", "barndoor-h", "barndoor-dbl", "barndoor-dtl", "barnvee-u"],
        "Iris": ["iris-rect", "four-box-wipe-ci"],
        "Clock": ["clock-cw12"]
    })
    function sectionOf(item) {
        for (var s in typesOf) if (typesOf[s].indexOf(item.type) !== -1) return s
        return "Wipe"
    }
    function chooseType(type) {
        if (!info || !info.isVideo || type === currentType) return
        pauseIfPlaying()
        timelinePanel.setTransitionTypeById(transId, type)
        returnFocus()
    }
    // another transition: its type is in sight
    function showCurrent() { if (cards.visible) cards.reveal(currentType) }

    // Softness / direction apply to wipes only (a dissolve has no edge).
    readonly property bool isWipe: info !== null && info.isVideo
                                   && info.type !== "crossfade" && info.type !== "dissolve"
    // Softness is shown in percent of the wipe range: 0 = hard edge, 100 = the
    // whole range is a soft edge. Stored as GES "border" (0..65536).
    function syncWipeParams() {
        if (!info) return
        if (!softSlider.pressed) softSlider.value = Math.round(info.border * 100 / 65536)
        invertCheck.checked = info.invert
    }
    function commitWipeParams() {
        if (!info || !isWipe) return
        timelinePanel.setTransitionParamsById(transId, softSlider.value * 65536 / 100, invertCheck.checked)
    }
    function syncFields() {
        if (!info) { secField.text = ""; frameField.text = ""; return }
        // (asked now: `fps` may still be that of the project before)
        var rate = timelinePanel.projectFps()
        secField.text = info.duration.toFixed(2)
        frameField.text = String(Math.round(info.duration * rate))
    }
    function commitSeconds(sec) {
        if (!info || isNaN(sec) || !(sec > 0)) { syncFields(); return }
        if (info && Math.abs(timelinePanel.snapTransitionDuration(transId, sec) - info.duration) > 1e-6)
            pauseIfPlaying()
        timelinePanel.setTransitionDurationById(transId, sec)
        syncFields()
    }

    onInfoChanged: {
        syncWipeParams()
        if (!busy) syncFields()
        // The transition is gone (removed, undone, clip deleted): drop the
        // selection once the dust of a multi-step model edit has settled.
        if (transId !== "" && info === null) goneTimer.restart()
    }
    onTransIdChanged: { syncFields(); syncWipeParams(); Qt.callLater(showCurrent) }
    Component.onCompleted: { syncFields(); syncWipeParams() }

    Timer {
        id: goneTimer
        interval: 0
        onTriggered: {
            if (panel.timelinePanel && panel.transId !== ""
                    && panel.timelinePanel.transitionInfo(panel.transId) === null)
                panel.timelinePanel.clearTransitionSelection()
        }
    }

    Rectangle { anchors.fill: parent; color: "#101214" }

    // ---- nothing selected ----
    Label {
        anchors.fill: parent
        anchors.margins: 12
        visible: panel.info === null
        text: "Click a transition on the timeline to edit it."
        color: "#999999"
        wrapMode: Text.WordWrap
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }

    // ---- selected transition: the types, and its settings beside them (below, when it is narrow) ----
    readonly property bool wide: width >= 480
    CardBrowser {
        id: cards
        objectName: "transitionBrowser"
        x: 8; y: 8
        width: (panel.wide ? flick.x : panel.width) - 16
        height: (panel.wide ? panel.height : flick.y) - 16
        visible: panel.info !== null && panel.info.isVideo
        onVisibleChanged: Qt.callLater(panel.showCurrent)
        enabled: !panel.locked
        opacity: enabled ? 1.0 : 0.55
        kind: "transition"
        settingsKey: "transitions/favourites"
        sections: ["Dissolve", "Wipe", "Box", "Doors", "Iris", "Clock"]
        sectionOf: panel.sectionOf
        items: panel.types
        card: TransitionCard {
            required property var modelData
            type: modelData.type
            name: modelData.name
            browser: cards
            width: cards.cardWidth
            current: type === panel.currentType
            onChosen: panel.chooseType(type)
        }
    }

    Flickable {
        id: flick
        x: cards.visible && panel.wide ? panel.width - width - 8 : 8
        y: cards.visible && !panel.wide ? Math.round(panel.height * 0.55) : 8
        width: cards.visible && panel.wide ? 200 : panel.width - 16
        height: panel.height - y - 8
        visible: panel.info !== null
        clip: true
        contentWidth: width
        contentHeight: form.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { }

        ColumnLayout {
            id: form
            enabled: !panel.locked
            opacity: enabled ? 1.0 : 0.55
            width: flick.width
            spacing: 8

            Label {
                objectName: "transitionTitle"
                text: panel.kindName()
                color: "white"
                font.bold: true
                font.pixelSize: 14
            }
            Label {
                Layout.fillWidth: true
                text: panel.info ? ("Track " + panel.info.trackId) : ""
                color: "#cccccc"
                font.pixelSize: 12
            }
            Label {
                Layout.fillWidth: true
                text: panel.info ? (panel.info.clipAName + "  →  " + panel.info.clipBName) : ""
                color: "#cccccc"
                font.pixelSize: 12
                elide: Text.ElideMiddle
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: "#2a2d31" }

            Label {
                Layout.fillWidth: true
                visible: panel.info !== null && !panel.info.isVideo
                text: "Audio transitions are always a linear crossfade."
                color: "#999999"
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }

            Label { text: "Softness"; color: "#cccccc"; visible: panel.isWipe }
            RowLayout {
                visible: panel.isWipe
                spacing: 8
                Slider {
                    id: softSlider
                    objectName: "transitionSoftness"
                    Layout.fillWidth: true
                    from: 0; to: 100; stepSize: 1
                    // one undoable edit per drag: committed on release (or per
                    // key step), not per mouse move
                    onMoved: if (!pressed && !softWheel.active) panel.commitWipeParams()
                    onPressedChanged: if (!pressed) panel.commitWipeParams()
                    // a burst of wheel notches = one undoable edit, committed when the wheel stops
                    WheelStep { id: softWheel; onWheelFinished: panel.commitWipeParams() }
                }
                Label { text: Math.round(softSlider.value) + " %"; color: "#cccccc"; Layout.preferredWidth: 40 }
            }
            CheckBox {
                id: invertCheck
                objectName: "transitionInvert"
                visible: panel.isWipe
                text: "Reverse direction"
                onToggled: panel.commitWipeParams()
            }

            Label { text: "Duration"; color: "#cccccc" }
            RowLayout {
                spacing: 8
                TextField {
                    id: secField
                    objectName: "transitionDurSeconds"
                    Layout.preferredWidth: 70
                    selectByMouse: true
                    horizontalAlignment: Text.AlignRight
                    validator: RegularExpressionValidator { regularExpression: /^[0-9]{0,4}([.,][0-9]{0,2})?$/ }
                    onTextEdited: {
                        var v = parseFloat(text.replace(",", "."))
                        if (!isNaN(v)) frameField.text = String(Math.round(v * panel.fps))
                    }
                    onAccepted: { panel.commitSeconds(parseFloat(text.replace(",", "."))); panel.returnFocus() }
                    onActiveFocusChanged: {
                        if (activeFocus) selectAll()
                        else panel.commitSeconds(parseFloat(text.replace(",", ".")))
                    }
                    Keys.onEscapePressed: { panel.syncFields(); panel.returnFocus() }
                }
                Label { text: "s"; color: "#cccccc" }
                TextField {
                    id: frameField
                    objectName: "transitionDurFrames"
                    Layout.preferredWidth: 60
                    selectByMouse: true
                    horizontalAlignment: Text.AlignRight
                    validator: IntValidator { bottom: 0; top: 99999 }
                    onTextEdited: {
                        var f = parseInt(text)
                        if (!isNaN(f)) secField.text = (f / panel.fps).toFixed(2)
                    }
                    onAccepted: { panel.commitSeconds(parseInt(text) / panel.fps); panel.returnFocus() }
                    onActiveFocusChanged: {
                        if (activeFocus) selectAll()
                        else panel.commitSeconds(parseInt(text) / panel.fps)
                    }
                    Keys.onEscapePressed: { panel.syncFields(); panel.returnFocus() }
                }
                Label { text: "f"; color: "#cccccc" }
            }
            Label {
                Layout.fillWidth: true
                visible: panel.info !== null && panel.info.range !== null
                text: panel.info && panel.info.range
                      ? ("Allowed: " + panel.info.range.min.toFixed(2) + " - " + panel.info.range.max.toFixed(2) + " s")
                      : ""
                color: "#999999"
                font.pixelSize: 11
            }

            Button {
                objectName: "transitionRemoveButton"
                Layout.topMargin: 6
                text: "Remove transition"
                onClicked: {
                    var id = panel.transId
                    panel.timelinePanel.removeTransitionById(id)
                    panel.timelinePanel.clearTransitionSelection()
                    panel.returnFocus()
                }
            }
        }
    }
}
