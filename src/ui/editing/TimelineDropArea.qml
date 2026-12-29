import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

DropArea {
    id: dropArea
    objectName: "timelineDropArea"

    property var timeline
    property var clips
    property var workspace: null  // Reference to EditingWorkspace
    property var flickable: null  // Reference to Flickable for coordinate mapping
    property int headerWidth: 0  // Track headers width to offset x coordinate

    // Preview state
    property bool showPreview: false
    property real previewX: 0
    property real previewDuration: 0
    property string previewVideoTrackId: ""
    property string previewAudioTrackId: ""
    property string previewName: ""
    property bool previewIsValid: true
    property bool previewHasAudio: true
    property bool previewHasVideo: true
    property string lockedTrack: ""   // the lock that refuses the hovered place
    property bool isTitle: false      // it may be let go on a clip: it goes above that
    property bool noRoomAbove: false
    // Push: the plan of the hovered place when it only fits by moving clips.
    property var pushPlan: null
    property real pushStart: 0
    readonly property string pushLabel: pushPlan && pushPlan.shift > 0 ? "+" + timecode(pushPlan.shift) : ""

    // An edge this close to a neighbour's (in pixels) goes onto it.
    readonly property real magnet: 10

    // Store last drag position for recalculation during scroll
    property real lastDragX: 0
    property real lastDragY: 0

    // "project-bin-clip": an item dragged out of the Project Bin.
    // "new-title-clip":   the Title of the Generators tab
    //                     (GeneratorList.qml). It speaks the same
    //                     "application/x-video-clip" payload, with
    //                     clipKind "title" and no itemId, so everything
    //                     below (preview, wall-snapping, placement) is
    //                     shared; the only extra step at drop time is
    //                     minting the backing Project Bin item.
    // Effect presets use a third key ("effect-preset") which only
    // TimelineClip.qml's own DropArea accepts, so an apply-to-clip drag
    // can never be mistaken for a create-a-clip drag here.
    keys: ["project-bin-clip", "new-title-clip"]

    // A dragged timeline: TimelineStore.nestedPlacement(), else null; refusal:
    // why it cannot be placed on this timeline ("" = it can).
    property var nested: null
    property string refusal: ""
    property string readItem: ""      // the dragged file, while it is still being read

    // Its length and sound are known now (or cannot be read).
    function fileRead(itemId) {
        if (itemId !== readItem || readItem === "") return
        var bin = Backend.projectBinModel
        readItem = ""
        refusal = ""
        previewHasAudio = bin.itemHasAudio(itemId)
        previewHasVideo = bin.itemHasVideo(itemId)
        if (!readPart) previewDuration = timeline.durationToSeconds(bin.getItemMetadata(itemId).duration)
        if (showPreview) updatePreviewPosition(lastDragX, lastDragY)
    }
    property bool readPart: false     // the drag says itself which part of it
    Connections {
        target: Backend.projectBinModel
        function onItemMetadataUpdated(itemId) { dropArea.fileRead(itemId) }
        function onItemMetadataFailed(itemId) { dropArea.fileRead(itemId) }
    }

    // Recalculate preview position when flickable scrolls
    Connections {
        target: flickable
        function onContentXChanged() {
            if (showPreview && flickable) {
                // Recalculate using last known drag position
                updatePreviewPosition(lastDragX, lastDragY)
            }
        }
    }

    onEntered: function(drag) {
        console.log("TimelineDropArea: drag entered, keys:", drag.keys, "pos:", drag.x, drag.y)
        drag.accepted = true

        // Parse clip data for preview
        if (drag.source && drag.source.Drag && drag.source.Drag.mimeData) {
            var md = drag.source.Drag.mimeData
            if (md["application/x-video-clip"]) {
                var cd = JSON.parse(md["application/x-video-clip"])
                refusal = ""
                readItem = ""
                if (cd.clipKind === "timeline") {      // only its id is dragged: asked now
                    nested = timeline.workspace.timelineStore.nestedPlacement(cd.timelineRef)
                    if (!nested.ok) refusal = "Cannot place it: " + nested.reason
                    // (a clip's row of the Virtual tab drags its part of it)
                    if (nested.ok && cd.durationSeconds !== undefined)
                        Object.assign(nested.clip, { sourceOffset: cd.sourceOffset, durationSeconds: cd.durationSeconds })
                    cd = nested.ok ? nested.clip : { durationSeconds: 0, itemName: "" }
                } else nested = null
                isTitle = cd.clipKind === "title"
                // (the Clip Monitor drags a part of the source)
                previewDuration = cd.durationSeconds !== undefined ? cd.durationSeconds
                                                                   : timeline.durationToSeconds(cd.duration)
                previewName = cd.itemName || "Clip"
                // Live lookup instead of the drag-start snapshot (cd.hasAudio) -
                // that snapshot is captured right when the drag begins, which
                // can race ahead of MetadataExtractor's async audio-codec probe
                // for a file just added moments earlier, wrongly reporting "no
                // audio" for files that do have an audio track.
                // (ownStreams: a timeline clip's row or part, with its own)
                var live = cd.itemId && !cd.ownStreams
                previewHasAudio = live ? Backend.projectBinModel.itemHasAudio(cd.itemId) : (cd.hasAudio !== false)
                previewHasVideo = live ? Backend.projectBinModel.itemHasVideo(cd.itemId) : (cd.hasVideo !== false)
                if (live && !cd.clipKind) {
                    readPart = cd.durationSeconds !== undefined
                    if (Backend.projectBinModel.itemStillRead(cd.itemId)) {
                        readItem = cd.itemId
                        refusal = "This file is still being read. Try again in a moment."
                    } else if (!readPart) {     // (read after the drag began)
                        previewDuration = timeline.durationToSeconds(Backend.projectBinModel.getItemMetadata(cd.itemId).duration || cd.duration)
                    }
                }
                showPreview = true
                console.log("TimelineDropArea: Preview enabled, duration:", previewDuration, "name:", previewName, "hasVideo:", previewHasVideo, "hasAudio:", previewHasAudio)
                // (a quick drag may be let go here without another move)
                lastDragX = drag.x
                lastDragY = drag.y
                updatePreviewPosition(drag.x, drag.y)
            }
        }
    }

    function updatePreviewPosition(dragX, dragY) {
        // drag.x is relative to DropArea (starts at x=0), subtract headerWidth to get track area position
        var trackX = dragX - headerWidth
        // Add flickable scroll position to get content position
        var contentX = trackX + (flickable ? flickable.contentX : 0)

        // Edge scrolling logic (same as TimelineClip)
        if (flickable) {
            var scrollZone = 50
            var viewportWidth = flickable.width

            if (trackX > viewportWidth - scrollZone) {
                // Near right edge, scroll right
                timeline.scrollDirection = 1
            } else if (trackX < scrollZone) {
                // Near left edge, scroll left
                timeline.scrollDirection = -1
            } else {
                // In the middle, no scrolling
                timeline.scrollDirection = 0
            }
        }

        // Snap to 0 if negative
        var dropX = Math.max(0, contentX)
        var targetTrackId = timeline.getTrackIdFromY(dragY)
        lockedTrack = ""
        noRoomAbove = false
        pushPlan = null

        if (!targetTrackId || refusal !== "") {
            previewIsValid = false
            hidePreviewShowProxy()
            return
        }

        var targetTrackType = timeline.getTrackType(targetTrackId)

        // Drop validation based on track type and source content
        if (targetTrackType === "video") {
            // Video track: only if source has video
            if (!previewHasVideo) {
                previewIsValid = false
                hidePreviewShowProxy()
                return
            }
        } else if (targetTrackType === "audio") {
            // Audio track: only if source is audio-only (no video)
            if (previewHasVideo) {
                previewIsValid = false
                hidePreviewShowProxy()
                return
            }
        } else {
            previewIsValid = false
            hidePreviewShowProxy()
            return
        }

        if (isTitle && !timeline.pushEnabled
                && timeline.hasOverlapInRange(targetTrackId, dropX / timeline.pixelsPerSecond, dropX / timeline.pixelsPerSecond + 1e-3, null)) {
            var above = roomAbove(targetTrackId, dropX)
            noRoomAbove = above === null
            previewIsValid = !noRoomAbove
            if (noRoomAbove) { hidePreviewShowProxy(); return }
            previewVideoTrackId = above.trackId
            previewAudioTrackId = ""
            previewX = above.x
            if (workspace) workspace.timelineDropActive = true
            return
        }

        previewVideoTrackId = targetTrackId

        // Find corresponding audio track (only for video tracks that split into V+A)
        var audioTrackId = ""
        if (targetTrackType === "video") {
            audioTrackId = timeline.getCorrespondingAudioTrack(targetTrackId) || ""
        }
        previewAudioTrackId = audioTrackId

        // Nothing is placed on a locked track (nor its linked audio).
        lockedTrack = timeline.isTrackLocked(targetTrackId) ? targetTrackId
                    : (previewHasAudio && audioTrackId && timeline.isTrackLocked(audioTrackId) ? audioTrackId : "")
        if (lockedTrack !== "") {
            previewIsValid = false
            hidePreviewShowProxy()
            return
        }

        // Calculate clip width in pixels
        var clipWidth = previewDuration * timeline.pixelsPerSecond

        // Find valid position using same logic as TimelineClip
        var result = findValidDropPosition(dropX, clipWidth, targetTrackId, audioTrackId)

        if (result.valid) {
            previewX = result.x
            previewIsValid = true
            // Hide drag proxy, show preview
            if (workspace) {
                workspace.timelineDropActive = true
            }
        } else if (timeline.pushEnabled && planPush(dropX, targetTrackId, audioTrackId)) {
            previewX = pushStart * timeline.pixelsPerSecond
            previewIsValid = true
            if (workspace) {
                workspace.timelineDropActive = true
            }
        } else {
            previewIsValid = false
            hidePreviewShowProxy()
        }
    }

    // The nearest video track above this one that is not locked and has room
    // there: { trackId, x }, else null. No track is made for it.
    function roomAbove(trackId, leftX) {
        var tracks = timeline.tracksModel, at = -1
        for (var i = 0; i < tracks.count; i++) if (tracks.get(i).trackId === trackId) at = i
        for (i = at - 1; i >= 0; i--) {
            var t = tracks.get(i)
            if (t.type !== "video" || t.locked) continue
            var place = findValidDropPosition(leftX, previewDuration * timeline.pixelsPerSecond, t.trackId, "")
            if (place.valid && Math.abs(place.x - leftX) <= magnet) return { trackId: t.trackId, x: place.x }
        }
        return null
    }

    // The dragged item's left edge, put on a clip edge of the target track
    // when one is within a few pixels, and what has to move for it there.
    function planPush(leftX, trackId, audioTrackId) {
        var at = leftX / timeline.pixelsPerSecond
        var best = magnet / timeline.pixelsPerSecond
        var snapped = at
        var all = timeline.clipboard.planClips()
        for (var i = 0; i < all.length; i++) {
            if (all[i].trackId !== trackId) continue
            var edges = [all[i].startTime, all[i].startTime + all[i].durationSeconds]
            for (var k = 0; k < 2; k++)
                if (Math.abs(edges[k] - at) < best) { best = Math.abs(edges[k] - at); snapped = edges[k] }
        }
        var pieces = [{ trackId: trackId, start: snapped, end: snapped + previewDuration }]
        if (previewHasVideo && previewHasAudio && audioTrackId)
            pieces.push({ trackId: audioTrackId, start: snapped, end: snapped + previewDuration })
        var plan = timeline.clipboard.planFor(pieces)
        if (!plan.ok) return false
        pushPlan = plan
        pushStart = snapped + plan.offset
        return true
    }

    function timecode(seconds) {
        var rate = timeline.projectFps()
        var fps = Math.max(1, Math.round(rate))
        var frames = Math.round(seconds * rate)
        var s = Math.floor(frames / fps)
        function two(n) { return n < 10 ? "0" + n : "" + n }
        return two(Math.floor(s / 3600)) + ":" + two(Math.floor(s / 60) % 60) + ":" + two(s % 60) + ":" + two(frames % fps)
    }

    onPositionChanged: function(drag) {
        if (!showPreview) return

        // Store last drag position
        lastDragX = drag.x
        lastDragY = drag.y

        // Update preview
        updatePreviewPosition(drag.x, drag.y)
    }

    function findValidDropPosition(suggestedX, clipWidth, videoTrackId, audioTrackId) {
        // Find walls (obstacles) on video track
        var videoWalls = findTrackWalls(suggestedX, clipWidth, videoTrackId, null)

        // Find walls on audio track if applicable
        var audioWalls = { leftWall: 0, rightWall: 99999999 }
        if (previewHasAudio && audioTrackId) {
            audioWalls = findTrackWalls(suggestedX, clipWidth, audioTrackId, null)
        }

        // Combined walls - most restrictive
        var leftWall = Math.max(videoWalls.leftWall, audioWalls.leftWall)
        var rightWall = Math.min(videoWalls.rightWall, audioWalls.rightWall)

        // Calculate final (snapped) position - the wall/bucket logic
        // above is kept ONLY for this: where to snap the drop so it
        // touches a neighboring clip cleanly instead of needing
        // pixel-perfect aim. It is NOT trusted for validity - see
        // TimelinePanel.hasOverlapInRange()'s comment: the center-based
        // bucket it's built on can pick the wrong neighbor as "the"
        // wall when the dragged item is much wider than the gap (a
        // title's fixed default duration into a short gap between two
        // existing clips, confirmed by a real user report), silently
        // under-reporting how far away the true obstacle is. Validity
        // is decided solely by the direct, authoritative overlap check
        // below, against the final (already-snapped) position.
        var finalX = suggestedX
        if (finalX < leftWall) finalX = leftWall
        if (finalX + clipWidth > rightWall) finalX = rightWall - clipWidth

        function free(x) {
            // (touching is no overlap, whatever the pixel rounding says)
            var startSec = x / timeline.pixelsPerSecond + 1e-6
            var endSec = (x + clipWidth) / timeline.pixelsPerSecond - 1e-6
            return x >= 0 && !timeline.hasOverlapInRange(videoTrackId, startSec, endSec, null)
                   && !(previewHasAudio && audioTrackId
                        && timeline.hasOverlapInRange(audioTrackId, startSec, endSec, null))
        }

        // Magnet: the start onto the left neighbour's end (or the timeline's
        // start), the end onto the right neighbour's start; the nearer one.
        var toLeft = finalX - leftWall, toRight = rightWall - (finalX + clipWidth)
        if (Math.min(toLeft, toRight) <= magnet) {
            var onEdge = toLeft <= toRight ? leftWall : rightWall - clipWidth
            if (free(onEdge)) finalX = onEdge
        }
        return { valid: free(finalX), x: finalX }
    }

    function findTrackWalls(suggestedX, clipWidth, trackId, excludeClipId) {
        var mouseCenter = suggestedX + (clipWidth / 2)
        var centerSeconds = mouseCenter / timeline.pixelsPerSecond
        var excludeIds = excludeClipId ? [excludeClipId] : []
        var walls = timeline.getTrackWallsIndexed(trackId, centerSeconds, excludeIds)
        return { leftWall: walls.l, rightWall: walls.r }
    }

    function hidePreviewShowProxy() {
        console.log("TimelineDropArea.hidePreviewShowProxy() called - invalid position, showing drag proxy")
        // Show the drag proxy again (invalid position)
        if (workspace) {
            workspace.timelineDropActive = false
        }
    }

    onExited: {
        console.log("TimelineDropArea: drag EXITED - showPreview was:", showPreview, "previewX was:", previewX, "previewIsValid was:", previewIsValid)
        showPreview = false
        previewVideoTrackId = ""
        previewAudioTrackId = ""

        // Stop scrolling
        if (timeline) {
            timeline.scrollDirection = 0
        }

        // Show the drag proxy again
        if (workspace) {
            workspace.timelineDropActive = false
            console.log("TimelineDropArea: Set timelineDropActive = false")
        }
    }

    onDropped: function(drop) {
        console.log("TimelineDropArea: drop received")
        if (showPreview) updatePreviewPosition(drop.x, drop.y)
        showPreview = false

        // Stop scrolling
        if (timeline) {
            timeline.scrollDirection = 0
        }

        // Hide the drag proxy
        if (workspace) {
            workspace.timelineDropActive = false
        }

        if (!drop.source.Drag.mimeData) return

        // Only accept if preview was valid
        if (!previewIsValid) {
            if (refusal !== "") timeline.showTimelineNotice(refusal)
            else if (noRoomAbove) timeline.showTimelineNotice("There is no free place on a video track above this clip. Add a video track first.")
            else if (lockedTrack !== "") timeline.lockedNotice(lockedTrack)
            else if (drop.source.Drag.keys.indexOf("project-bin-clip") >= 0
                     && String(drop.source.Drag.mimeData["application/x-video-clip"] || "").indexOf('"fromMonitor":true') >= 0)
                timeline.showTimelineNotice("Cannot insert the clip there.")
            drop.accepted = false
            return
        }

        var md = drop.source.Drag.mimeData
        var dropTime = previewX / timeline.pixelsPerSecond  // Use calculated preview position

        if (!previewVideoTrackId) {
            drop.accepted = false
            return
        }

        if (md["application/x-video-clip"]) {
            var cd = nested ? nested.clip : JSON.parse(md["application/x-video-clip"])
            // The placement itself (title / audio-only / video + linked
            // audio, ONE undo step "Add clip") lives in
            // TimelinePanel.placeBinClip() - shared with the MCP add_clip
            // tool, so the drop and the tool can never diverge.
            var placement = {
                sourceItemId: cd.itemId || "",
                itemName: cd.itemName,
                itemPath: cd.itemPath,
                clipKind: cd.clipKind || "",
                titleParams: cd.titleParams || "",
                timelineRef: cd.timelineRef || "",
                nestedLength: cd.nestedLength || 0,
                videoTrackId: previewVideoTrackId,
                audioTrackId: cd.ownStreams && !cd.hasAudio ? "" : previewAudioTrackId,
                startTime: dropTime,
                durationSeconds: previewDuration,
                sourceOffset: cd.sourceOffset || 0,
                hasAudio: cd.hasAudio,
                hasVideo: cd.hasVideo,
                logKind: "drop"
            }
            var made = pushPlan ? timeline.clipboard.placeWithPlan(placement, pushPlan) : timeline.placeBinClip(placement)
            if (isTitle && made && made.clipId) timeline.selectOnly(made.clipId)      // its settings come up
            drop.accept(Qt.CopyAction)
        }
    }

    // How far Push will move clips for the hovered place
    Rectangle {
        objectName: "pushShiftLabel"
        visible: (videoPreview.visible || audioPreview.visible) && dropArea.pushLabel !== ""
        x: headerWidth + previewX - (flickable ? flickable.contentX : 0)
        y: videoPreview.visible ? videoPreview.y : audioPreview.y
        z: 50
        width: shiftText.implicitWidth + 10
        height: shiftText.implicitHeight + 4
        color: "#e0202326"
        border.color: "#3daee9"
        radius: 3
        Text {
            id: shiftText
            objectName: "pushShiftText"
            anchors.centerIn: parent
            text: dropArea.pushLabel
            color: "white"
            font.pixelSize: 11
            font.family: "monospace"
        }
    }

    // Video clip preview
    Rectangle {
        id: videoPreview
        visible: showPreview && previewIsValid && previewVideoTrackId !== "" && timeline.getTrackType(previewVideoTrackId) === "video"
        x: headerWidth + previewX - (flickable ? flickable.contentX : 0)
        y: timeline ? timeline.getTrackYPosition(previewVideoTrackId) + 5 : 0
        width: previewDuration * (timeline ? timeline.pixelsPerSecond : 50)
        height: timeline ? timeline.clipHeight : 50
        color: "#4a9eff"
        opacity: 0.7
        radius: 3
        border.color: "#88bbff"
        border.width: 2

        Text {
            anchors.centerIn: parent
            text: previewName
            color: "white"
            font.pixelSize: 10
            elide: Text.ElideRight
            width: parent.width - 10
        }
    }

    // Audio clip preview (linked audio on video track drop, or direct audio track drop)
    Rectangle {
        id: audioPreview
        visible: showPreview && previewIsValid && (
            (previewAudioTrackId !== "" && previewHasAudio && timeline.getTrackType(previewVideoTrackId) === "video") ||
            timeline.getTrackType(previewVideoTrackId) === "audio"
        )
        x: headerWidth + previewX - (flickable ? flickable.contentX : 0)
        y: {
            if (timeline.getTrackType(previewVideoTrackId) === "audio")
                return timeline ? timeline.getTrackYPosition(previewVideoTrackId) + 5 : 0
            return timeline ? timeline.getTrackYPosition(previewAudioTrackId) + 5 : 0
        }
        width: previewDuration * (timeline ? timeline.pixelsPerSecond : 50)
        height: timeline ? timeline.clipHeight : 50
        color: "#ff9e4a"
        opacity: 0.7
        radius: 3
        border.color: "#ffcc88"
        border.width: 2

        Text {
            anchors.centerIn: parent
            text: timeline.getTrackType(previewVideoTrackId) === "audio" ? previewName : previewName + " (Audio)"
            color: "white"
            font.pixelSize: 10
            elide: Text.ElideRight
            width: parent.width - 10
        }
    }
}
