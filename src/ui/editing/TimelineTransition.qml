import QtQuick
import QtQuick.Controls

Item {
    id: transitionItem

    // Parent references
    property var timeline
    property var clips

    // Properties from model
    property bool transitionActive: model.hasTransition === true
    // Live drag-resize preview (seconds, <= 0: none). Only the bar itself
    // is previewed; the model changes once, on release.
    property real previewDuration: -1
    property real previewLeftSec: 0
    readonly property bool resizing: previewDuration > 0
    property real transDuration: previewDuration > 0 ? previewDuration
                                 : (model.transitionDuration || timeline.defaultTransitionDuration)
    // NOT used for applyTransition()/removeTransition() anymore - see
    // TimelinePanel.applyTransitionById()/removeTransitionById() for why
    // (index is the clipsModel row only as long as every row has exactly
    // one delegate; under any future filtered/virtualized view it would
    // be the position within the filtered group instead, silently
    // applying/removing a transition on the wrong clip).
    property string ownerClipId: model.clipId || ""  // Azonosítás transition mozgatáshoz

    readonly property real overlapStartSeconds: model.startTime + model.durationSeconds - transDuration
    // The bar covers exactly the time the transition runs.
    x: transitionActive
       ? (resizing ? previewLeftSec * timeline.pixelsPerSecond
                   : overlapStartSeconds * timeline.pixelsPerSecond)
       : ((model.startTime + model.durationSeconds) * timeline.pixelsPerSecond) - 12 // Gomb pozíciója (fél gomb szélesség)

    // See TimelineClip.qml's y binding for why trackGeometryRevision is
    // deliberately read here via the comma expression.
    y: (timeline.trackGeometryRevision, timeline.getTrackYPosition(model.trackId) + 5)

    // Visszaköti a binding-et drag után (mint TimelineClip-ben)
    function rebindPosition() {
        x = Qt.binding(function() {
            return transitionActive
                ? (resizing ? previewLeftSec * timeline.pixelsPerSecond
                            : overlapStartSeconds * timeline.pixelsPerSecond)
                : ((model.startTime + model.durationSeconds) * timeline.pixelsPerSecond) - 12
        })
        // y was never restored here before either - same bug/fix as
        // TimelineClip.qml's rebindPosition(): updateTransitionGroupPosition()
        // sets overlay.y imperatively while dragging a transition group.
        y = Qt.binding(function() {
            return (timeline.trackGeometryRevision, timeline.getTrackYPosition(model.trackId) + 5)
        })
    }
    
    // Szélesség: Aktív állapotban az átfedés hossza, inaktív állapotban a gomb mérete
    width: transitionActive ? (transDuration * timeline.pixelsPerSecond) : 24
    height: timeline.clipHeight

    // Láthatóság és Szomszéd keresés
    property bool hasNeighbor: false

    // Accessibility: a geometria mindig ezen a root Item-en stabil (a belső
    // "+" Rectangle opacity 0-ra animál hoverig, ami miatt Qt accessibility
    // nem adna érvényes Component/geometria interfészt rá), ezért ide kerül
    // a név/szerep UI-automatizáláshoz.
    objectName: "transitionSlot_" + ownerClipId
    Accessible.role: transitionActive ? Accessible.StaticText : Accessible.Button
    Accessible.name: transitionActive
        ? ("Transition: " + (model.transitionType || ""))
        : (hasNeighbor ? "Add Transition" : "")

    Connections {
        target: timeline
        function onRequestNeighborCheck() { transitionItem.checkForNeighbor() }
    }

    // onXChanged: checkForNeighbor() REMOVED - x is bound to
    // timeline.pixelsPerSecond (via model.startTime/durationSeconds),
    // so every zoom step changed x on every transition delegate, which
    // re-ran this O(n) scan n times = O(n^2) PER ZOOM STEP. Neighbour-ness
    // depends only on model times, never on pixel position, so this
    // binding was pure waste - zooming never needs a new answer.
    onVisibleChanged: if(visible) checkForNeighbor()

    function checkForNeighbor() {
        if (!visible || transitionActive) return
        hasNeighbor = false
        if (!timeline || !timeline.clipIndexByTrack) return

        // O(log n) binary search over the per-track index (rebuilt by
        // TimelinePanel.rebuildClipIndex() on every edit) instead of an
        // O(n) scan of the whole clips model per transition delegate.
        var arr = timeline.clipIndexByTrack[model.trackId]
        if (!arr || arr.length === 0) return

        var cutPointTime = model.startTime + model.durationSeconds
        var tolerance = 0.1

        var lo = 0, hi = arr.length
        while (lo < hi) {
            var mid = (lo + hi) >> 1
            if (arr[mid].startTime < cutPointTime - tolerance) lo = mid + 1
            else hi = mid
        }
        for (var k = lo; k < arr.length && arr[k].startTime <= cutPointTime + tolerance; k++) {
            if (arr[k].clipId !== model.clipId && Math.abs(arr[k].startTime - cutPointTime) < tolerance) {
                hasNeighbor = true
                break
            }
        }
    }

    // Delegate-regiszter szinkronizálása a timeline.transitionItemsByOwner
    // map-be (lásd TimelinePanel.qml és TimelineClip.qml's syncClipRegistration
    // ugyanezen minta). ownerClipId ugyanúgy nem stabil, mint clipId
    // TimelineClip.qml-ben - splitAtPlayhead() a model.clipId role-t
    // módosíthatja anélkül, hogy ez a delegate instance megsemmisülne.
    property string previousRegisteredOwnerClipId: ""
    function syncOwnerRegistration() {
        if (!timeline) return
        if (previousRegisteredOwnerClipId && previousRegisteredOwnerClipId !== ownerClipId && timeline.unregisterTransitionItem) {
            timeline.unregisterTransitionItem(previousRegisteredOwnerClipId, transitionItem)
        }
        if (ownerClipId && timeline.registerTransitionItem) {
            timeline.registerTransitionItem(ownerClipId, transitionItem)
        }
        previousRegisteredOwnerClipId = ownerClipId
    }
    onOwnerClipIdChanged: syncOwnerRegistration()

    Component.onCompleted: {
        syncOwnerRegistration()
        checkForNeighbor()
    }

    Component.onDestruction: {
        if (timeline && timeline.unregisterTransitionItem && previousRegisteredOwnerClipId) {
            timeline.unregisterTransitionItem(previousRegisteredOwnerClipId, transitionItem)
        }
    }

    // --- "+" GOMB (Inaktív állapot) ---
    Rectangle {
        width: 24
        height: 24
        anchors.centerIn: parent

        radius: 12
        color: "white"
        border.color: "#333"
        border.width: 1
        visible: !parent.transitionActive && parent.hasNeighbor && !transitionItem.editLocked
        opacity: ma.containsMouse ? 1.0 : 0.0

        Behavior on opacity { NumberAnimation { duration: 200 } }

        Text { 
            anchors.centerIn: parent
            text: "+"
            font.bold: true
            color: "#333"
            y: -1 
        }

        MouseArea {
            id: ma
            anchors.fill: parent
            hoverEnabled: true
            onClicked: {
                var transType = model.trackId.startsWith("V") ? "dissolve" : "crossfade"
                console.log("Adding", transType, "to clip:", ownerClipId, "on track:", model.trackId)
                timeline.applyTransitionById(ownerClipId)
            }
        }
    }

    readonly property bool editLocked: timeline.lockedClipIds.has(ownerClipId)
    readonly property bool selected: transitionActive && timeline.selectedTransitionId === ownerClipId
    function formatDuration(d) {
        var fps = timeline.projectFps()
        return d.toFixed(2) + " s (" + Math.round(d * fps) + " f)"
    }

    // --- The transition (Resolve's look): a white frame over the pictures, the
    // upper left half of it light, the clips' name rows stay free. Selected: red,
    // as a selected clip.
    Item {
        id: box
        objectName: "transitionBox"
        visible: parent.transitionActive
        anchors.fill: parent
        anchors.topMargin: 1
        anchors.bottomMargin: timeline.clipBarH + 1
        readonly property color tone: transitionItem.selected ? "#e64b3d" : "#ffffff"
        // on a very short one the frame leaves some of the picture free
        readonly property real frame: Math.max(1, Math.min(3, width / 5))

        Loader {
            anchors.fill: parent
            anchors.margins: 1
            active: transitionItem.transitionActive
            sourceComponent: Item {
                // the upper left half: a rectangle whose lower edge is the diagonal
                Item {
                    id: half
                    anchors.fill: parent
                    clip: true
                    Rectangle {
                        width: Math.hypot(half.width, half.height)
                        height: width
                        y: half.height - height
                        transformOrigin: Item.BottomLeft
                        rotation: -Math.atan2(half.height, half.width) * 180 / Math.PI
                        antialiasing: true
                        color: Qt.rgba(1, 1, 1, 0.45)
                    }
                }
                Rectangle {        // black edge outside and inside the frame
                    anchors.fill: parent
                    anchors.margins: -1
                    color: "transparent"
                    radius: 5
                    border.color: "#000000"
                    border.width: box.frame + 2
                }
                Rectangle {
                    anchors.fill: parent
                    color: "transparent"
                    radius: 4
                    border.color: box.tone
                    border.width: box.frame
                }
            }
        }

        // Transition szöveg - használjuk a model.transitionType-ot. A
        // mező most egy GES transition-type NICK-et hordozhat (pl.
        // "clock-cw12" egy importált luma wipe-ból, lásd
        // KdenliveImporter.cpp gesWipeNickForLumaResource()), nem csak
        // "dissolve"/"crossfade"-et - egy sima charAt(0).toUpperCase()
        // "Clock-cw12"-t adna, ezért a gyakori nickekhez emberi címke,
        // a többihez kötőjel-mentes title-case a fallback.
        // Shown only when it fits in the frame.
        Text {
            id: barLabel
            anchors.centerIn: parent
            visible: implicitWidth + 12 <= parent.width && implicitHeight + 10 <= parent.height
            text: {
                if (!model.transitionType) return "Transition"
                var type = model.transitionType
                // "crossfade" is the SAME GES type on both an audio and
                // a video transition clip (GES has no "dissolve" type at
                // all, see GesTransitions::nickToType()) - but the two
                // conventional NLE names for it differ by track type,
                // and an audio track can never show anything else (GES's
                // GESAudioTransition has no "type" property/enum at all -
                // it's always a fixed linear crossfade, nothing to pick).
                if (type === "crossfade" || type === "dissolve") {
                    return model.trackId && model.trackId.startsWith("A") ? "Crossfade" : "Dissolve"
                }
                var labels = {
                    "clock-cw12": "Clock Wipe",
                    "bar-wipe-lr": "Bar Wipe (H)",
                    "bar-wipe-tb": "Bar Wipe (V)",
                    "box-wipe-br": "Box Wipe",
                    "box-wipe-bl": "Box Wipe",
                    "box-wipe-rc": "Box Wipe",
                    "iris-rect": "Iris Wipe",
                    "barndoor-v": "Barn Door (H)",
                    "barndoor-h": "Barn Door (V)",
                    "barndoor-dbl": "Barn Door (Diag)",
                    "barndoor-dtl": "Barn Door (Diag)",
                    "diagonal-tl": "Diagonal Wipe",
                    "diagonal-tr": "Diagonal Wipe",
                    "barnvee-u": "Barn Vee",
                    "four-box-wipe-ci": "Double Iris"
                }
                if (labels[type]) return labels[type]
                var words = type.split("-")
                for (var i = 0; i < words.length; i++)
                    words[i] = words[i].charAt(0).toUpperCase() + words[i].slice(1)
                return words.join(" ")
            }
            color: "white"
            font.pixelSize: 9
            font.bold: true
            style: Text.Outline
            styleColor: "black"
        }
        
        // Törlés gomb (X) - Jobb oldalon. z magasabb mint transMa-é, hogy
        // a típus-váltó kattintás-területe (lejjebb) ne nyelje el a
        // törlés kattintást ezen a kis, átfedő résen.
        Rectangle {
            z: 2
            width: 14
            height: 14
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.topMargin: 6
            anchors.rightMargin: 8
            color: "#cc0000"
            radius: 7
            visible: transMa.containsMouse && !transitionItem.editLocked
            
            Text {
                anchors.centerIn: parent
                text: "×"
                color: "white"
                font.bold: true
                font.pixelSize: 10
                y: -1
            }
            
            MouseArea {
                anchors.fill: parent
                onClicked: {
                    console.log("Removing transition from clip:", ownerClipId)
                    timeline.removeTransitionById(ownerClipId)
                }
            }
        }

        // Click selects this transition (edited in the Transition tab next
        // to the timeline; type/duration/remove live there, not in a menu).
        MouseArea {
            id: transMa
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton
            propagateComposedEvents: true
            onClicked: timeline.selectTransition(ownerClipId)
        }

        // Name + duration on hover (not while dragging a handle - the
        // drag tooltip above shows then). Mainly for bars too short to
        // show their label.
        ToolTip {
            visible: transMa.containsMouse && !transitionItem.resizing
            delay: 600
            text: barLabel.text + " - " + transitionItem.formatDuration(transitionItem.transDuration)
        }

        // Resize handles at both ends of the bar. The left clip stays, the
        // right one slides (TimelinePanel.setTransitionDurationById()): the
        // box always ends with the left clip.
        // Whole project frames, one undo step on release.
        Repeater {
            model: 2
            Item {
                id: handle
                readonly property bool isLeft: index === 0
                visible: !transitionItem.editLocked
                z: 3
                width: Math.min(7, parent.width / 3)
                height: parent.height
                x: isLeft ? 0 : parent.width - width
                property real startGX: 0
                property real startDur: 0
                property real endSec: 0
                property real endDur: -1
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.SizeHorCursor
                    acceptedButtons: Qt.LeftButton
                    onPressed: function(mouse) {
                        handle.startGX = mapToGlobal(mouse.x, 0).x
                        handle.startDur = transitionItem.transDuration
                        handle.endSec = model.startTime + model.durationSeconds
                        handle.endDur = -1
                    }
                    onPositionChanged: function(mouse) {
                        if (!pressed) return
                        var dxSec = (mapToGlobal(mouse.x, 0).x - handle.startGX) / timeline.pixelsPerSecond
                        var raw = handle.isLeft ? handle.startDur - dxSec : handle.startDur + dxSec
                        var d = timeline.snapTransitionDuration(ownerClipId, raw)
                        handle.endDur = d
                        transitionItem.previewLeftSec = handle.endSec - d
                        transitionItem.previewDuration = d
                    }
                    onReleased: {
                        var d = handle.endDur
                        transitionItem.previewDuration = -1
                        if (d > 0) timeline.setTransitionDurationById(ownerClipId, d)
                        handle.endDur = -1
                    }
                    onCanceled: { transitionItem.previewDuration = -1; handle.endDur = -1 }
                    // propagateComposedEvents is off here on purpose: the
                    // press must not reach the type-menu area below.
                }
            }
        }

        // Duration tooltip while resizing: "1.20 s (30 f)".
        Rectangle {
            id: durTip
            visible: transitionItem.resizing
            z: 5
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.top
            anchors.bottomMargin: 4
            width: durTipText.implicitWidth + 12
            height: durTipText.implicitHeight + 6
            color: "#202020"
            border.color: "#b055ff"
            radius: 3
            Text {
                id: durTipText
                anchors.centerIn: parent
                color: "white"
                font.pixelSize: 11
                text: transitionItem.formatDuration(transitionItem.transDuration)
            }
        }
    }
}
