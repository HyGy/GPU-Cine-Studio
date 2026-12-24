import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import QtQuick.Dialogs
import VideoEditor 1.0
import "components"
import "editing/NestedTimelines.js" as Nested

Window {
    id: projectSettingsWindow
    title: "Project Settings — GPU Cine Studio"
    width: 850
    height: 860
    // Beállítunk minimum méretet, hogy ne essen szét az elrendezés átméretezéskor
    minimumWidth: 600
    minimumHeight: 560
    visible: false

    // Modális ablak beállítások
    modality: Qt.ApplicationModal
    flags: Qt.Dialog | Qt.WindowStaysOnTopHint

    // Property to determine if this is for a new project or editing existing
    property bool isNewProject: true

    // Track if project name was manually edited
    property bool projectNameManuallyEdited: false

    // Pozicionálás
    Component.onCompleted: {
        x = (Screen.width - width) / 2
        y = (Screen.height - height) / 2
    }

    // Load settings when window opens
    onVisibleChanged: {
        if (visible) {
            tlLoading = true
            timelinesPlan = null
            rescaleDecisions = ({})
            tlTied = []
            loadSettings()
            loadTimelines()
            tlLoading = false
            tabBar.currentIndex = initialTab
            initialTab = 0
            guardBypass = false
            openSnapshot = settingsSnapshot()
        }
    }

    // ---- Unsaved-changes guard ------------------------------------------------
    // Closing without OK (Cancel, the window's X, Esc) while a setting that OK
    // would save differs from what it was when the dialog opened asks first.
    // Not part of the snapshot (they act at once, not on OK): the Proxy tab's
    // add / generate-missing / delete of an EXISTING project's sets, the custom
    // profile editor's Save / Delete and Duplicate (profile store), and the
    // "last picked profile" preference. A new project's proxy list is pending
    // until OK, so it IS part of the snapshot.
    property string openSnapshot: ""
    property bool guardBypass: false
    function settingsSnapshot() {
        var rows = []
        for (var i = 0; i < tlModel.count; i++) {
            var r = tlModel.get(i)
            rows.push([r.id, r.name, r.comment, r.active, r.isNew, r.isDup, r.srcId, r.pw, r.ph, r.pfps, r.pname,
                       r.vTracks, r.aTracks, r.fitS, r.fitH, r.fitV])
        }
        return JSON.stringify({
            file: fileNameField.text, loc: projectLocationField.text, name: projectNameField.text,
            desc: projectDescriptionField.text,
            vthumb: videoThumbnailsCheckBox.checked, athumb: audioThumbnailsCheckBox.checked,
            canvas: canvasFrameCheckBox.checked, decoder: timelinePreviewCombo.currentIndex,
            pxOn: proxyEnabledCheckBox.checked, pxPause: proxyPauseDuringPlaybackCheckBox.checked,
            pxGenPaused: proxyGenerationPausedCheckBox.checked, pxDev: proxyComputeDeviceCombo.currentIndex,
            pxNew: isNewProject ? pxNewList : null, timelines: rows })
    }
    function hasUnsavedChanges() { return visible && openSnapshot !== "" && settingsSnapshot() !== openSnapshot }
    // Tab-level names of what differs, e.g. "Settings, Timelines"
    function changedAreas() {
        var a = JSON.parse(openSnapshot), b = JSON.parse(settingsSnapshot())
        var out = []
        var gen = ["file", "loc", "name", "desc", "vthumb", "athumb", "canvas", "decoder"]
        for (var i = 0; i < gen.length; i++) if (JSON.stringify(a[gen[i]]) !== JSON.stringify(b[gen[i]])) { out.push("Settings"); break }
        if (JSON.stringify(a.timelines) !== JSON.stringify(b.timelines)) out.push("Timelines")
        var px = ["pxOn", "pxPause", "pxGenPaused", "pxDev", "pxNew"]
        for (var j = 0; j < px.length; j++) if (JSON.stringify(a[px[j]]) !== JSON.stringify(b[px[j]])) { out.push("Proxy"); break }
        return out
    }
    // Cancel button / Esc: close at once, or ask first
    function requestClose() {
        if (hasUnsavedChanges()) { unsavedDialog.ask(); return }
        rejected()
        close()
    }
    function discardAndClose() {
        guardBypass = true
        rejected()
        close()
    }
    onClosing: function(close) {
        if (!guardBypass && hasUnsavedChanges()) {
            close.accepted = false
            unsavedDialog.ask()
        }
    }
    Shortcut {
        sequences: [StandardKey.Cancel]
        // popups (combo lists, the sub-dialogs) take Esc first
        enabled: projectSettingsWindow.visible && !projectSettingsWindow.anyPopupOpen()
        onActivated: projectSettingsWindow.requestClose()
    }
    function anyPopupOpen() {
        return profileEditor.opened || deleteProfileDialog.opened || pxRemoveDialog.opened
               || rescaleDialog.opened || connectedDialog.opened || unsavedDialog.opened
               || timelinePreviewCombo.popup.visible || pxAddRes.popup.visible || pxAddFmt.popup.visible
               || proxyComputeDeviceCombo.popup.visible
    }
    // test seams (popups are not in the children tree)
    function hasUnsavedChangesForTests() { return hasUnsavedChanges() }
    function requestCloseForTests() { requestClose() }
    function unsavedDialogVisibleForTests() { return unsavedDialog.opened }
    function unsavedTextForTests() { return unsavedText.text }
    function unsavedDiscardForTests() { unsavedDialog.discard() }
    function unsavedKeepForTests() { unsavedDialog.close() }
    function pressCancelForTests() { cancelButton.clicked() }
    function setDescriptionForTests(t) { projectDescriptionField.text = t }
    function descriptionForTests() { return projectDescriptionField.text }

    // ---- Timelines tab: the dialog works on its OWN copy of the project's
    // timelines (tlModel); OK hands the rows to the store as `timelinesPlan`
    // (main.qml -> TimelineStore.applyDialogPlan), Cancel discards them.
    // Per row: name, notes, profile (pw/ph/pfps, "auto" = Automatic), clip
    // fitting (fitS/fitH/fitV) and track counts. Track counts are editable
    // only on a row made with New in this dialog session (they set the tracks
    // the timeline is created with); a Duplicate copies its source's tracks
    // and an existing timeline's tracks are changed in the Editing workspace.
    property var timelineStore: null       // TimelineStore of the open project
    property int initialTab: 0              // tab to show when the dialog opens (1 = Timelines)
    property int tlSelected: 0
    property int tlCounter: 0
    property bool tlLoading: false          // tlSelect() is filling the bottom pane (no write-back)
    property bool tlTracksEditable: false   // the selected row is a New one (tlSelect)
    // Built by commitSettings() for an open project: main.qml applies it.
    property var timelinesPlan: null
    ListModel { id: tlModel }  // {id, name, comment, active, info, isNew, isDup, srcId, pw, ph, pfps, pname, vTracks, aTracks, fitS, fitH, fitV}

    function tlRowTracksEditable(i) { var r = tlModel.get(i); return !!(r && r.isNew && !r.isDup) }

    function tlRow(id, name, comment, active, isNew, srcId, prof, fit, tc, state) {
        return { id: id, name: name, comment: comment || "", active: active, isNew: isNew, isDup: false, srcId: srcId || "",
                 pw: String(prof.w), ph: String(prof.h), pfps: String(prof.fps), pname: prof.name || "",
                 vTracks: tc.video, aTracks: tc.audio,
                 fitS: String(fit.scaling), fitH: String(fit.anchorH), fitV: String(fit.anchorV),
                 info: tlInfo(state, tc.video, tc.audio, tlProfileText(prof)) }
    }
    // {w,h,fps,name} of a profileModel row ("auto" for Automatic)
    function tlProfOf(p) {
        if (!p || p.isAuto) return { w: "auto", h: "auto", fps: "auto", name: p ? p.name : "" }
        return { w: p.w, h: p.h, fps: String(p.fps), name: p.isTransient ? "" : p.name }
    }
    function tlSettingsProf(st) {
        var w = st ? st.width : "auto", h = st ? st.height : "auto", f = st ? st.fps : "auto"
        if (String(w) === "auto" || String(h) === "auto" || String(f) === "auto" || !(parseInt(w) > 0))
            return { w: "auto", h: "auto", fps: "auto", name: "" }
        return { w: parseInt(w), h: parseInt(h), fps: String(f), name: "" }
    }

    function loadTimelines() {
        tlModel.clear()
        var s = timelineStore
        var defFit = { scaling: fitControls.scaling, anchorH: fitControls.anchorH, anchorV: fitControls.anchorV }
        if (!isNewProject && s && s.order && s.order.length > 0) {
            s.captureActive()          // the live timeline's clips/tracks/profile are current
            for (var i = 0; i < s.order.length; i++) {
                var it = s.items.get(s.order[i])
                var st = s.normalizeSettings(it.settings)
                tlModel.append(tlRow(it.id, it.name, it.comment, it.id === s.activeId, false, "",
                                     tlSettingsProf(st), st.fit, s.trackCounts(it.state), it.state))
            }
        } else {
            var pi = profileList.currentIndex
            var prof = tlProfOf(profileModel.count > pi && pi >= 0 ? profileModel.get(pi) : null)
            var tc = { video: videoTracksSpinBox.value, audio: audioTracksSpinBox.value }
            tlModel.append(tlRow("tl1", "Timeline 1", "", true, true, "", prof, defFit, tc, null))
        }
        tlCounter = tlModel.count
        var sel = 0
        for (var j = 0; j < tlModel.count; j++) if (tlModel.get(j).active) sel = j
        tlSelect(sel)
    }
    // test seams
    property alias tlModel: tlModel
    function tlModelCount() { return tlModel.count }
    function tabBarIndex() { return tabBar.currentIndex }
    function setTab(i) { tabBar.currentIndex = i }
    function tabTitlesForTests() { var t = []; for (var i = 0; i < tabBar.count; ++i) t.push(tabBar.itemAt(i).text); return t.join(",") }
    // test seams: open the delete confirmation of the set with this key, accept it
    function pxAskRemoveForTests(key) {
        var rows = pxRows()
        for (var i = 0; i < rows.length; i++) if (rows[i].key === key) { pxRemoveDialog.ask(rows[i]); return true }
        return false
    }
    function pxAcceptRemoveForTests() { pxRemoveDialog.accept() }
    function pxRowsForTests() { return pxRows() }
    function pxAddForTests(res, fmtId) { return pxAdd(res, fmtId) }
    function pxGenerateMissingForTests(key) { pxGenerateMissing(key) }
    function setTrackCountsForTests(v, a) { videoTracksSpinBox.value = v; audioTracksSpinBox.value = a }
    function trackCountMaxForTests() { return [videoTracksSpinBox.to, audioTracksSpinBox.to] }
    // {v, a, vFrom, aFrom, enabled, tip} of the track spin boxes
    function trackSpinInfoForTests() {
        return { v: videoTracksSpinBox.value, a: audioTracksSpinBox.value,
                 enabled: videoTracksSpinBox.enabled && audioTracksSpinBox.enabled,
                 tip: tlTracksTip() }
    }
    function setFitForTests(sc, h, v) { fitControls.scaling = sc; fitControls.anchorH = h; fitControls.anchorV = v }
    // picks the profile row whose name is `name` for the selected timeline (a click on the list)
    function pickProfileForTests(name) {
        for (var i = 0; i < profileModel.count; i++)
            if (profileModel.get(i).name === name) { profileList.currentIndex = i; tlProfilePicked(i); return true }
        return false
    }
    function pressOkForTests() { okButton.clicked() }
    // {open, text} of the Rescale / Keep question; answer it ("rescale" | "keep")
    function rescaleQuestionForTests() {
        return { open: rescaleDialog.opened, text: rescaleText.text,
                 key: rescaleDialog.sizeChange ? rescaleDialog.sizeChange.key : "" }
    }
    // the same for the Connected Timelines window ("accept" | "reject")
    function connectedForTests() { return { open: connectedDialog.opened, asks: !!connectedDialog.change, text: connectedDialog.message } }
    function answerConnectedForTests(a) { if (a === "accept") connectedDialog.accept(); else connectedDialog.reject() }
    function answerRescaleForTests(d) { rescaleDialog.decide(d) }
    function selectedProfileNameForTests() {
        return profileList.currentIndex >= 0 ? profileModel.get(profileList.currentIndex).name : ""
    }
    function setTopPane(h) { tlTop.SplitView.preferredHeight = h }
    // {top, topMin, topContent, bottom, bottomContent, bottomBottom, okTop} - layout checks
    function tlLayoutInfo() {
        var ok = okButton
        return { split: tlSplit.height, top: tlTop.height, topMin: tlTop.SplitView.minimumHeight, topContent: tlTop.implicitHeight,
                 bottom: tlBottom.height, bottomContent: tlBottom.contentHeight,
                 bottomBottom: tlBottom.mapToItem(null, 0, tlBottom.height).y,
                 okTop: ok ? ok.mapToItem(null, 0, 0).y : -1 }
    }
    function tlTracksTip() {
        if (tlTracksEditable) return "The new timeline is created with these tracks"
        var r = (tlSelected >= 0 && tlSelected < tlModel.count) ? tlModel.get(tlSelected) : null
        if (r && r.isDup) return "A duplicate gets the tracks of the timeline it copies; tracks are changed in the Editing workspace"
        return "Tracks of an existing timeline are changed in the Editing workspace"
    }
    // The profileModel index for a row's profile (a transient row is added
    // when no saved profile has its numbers).
    function tlProfileIndexFor(r) {
        if (String(r.pw) === "auto") {
            for (var a = 0; a < profileModel.count; a++) if (profileModel.get(a).isAuto) return a
            return 0
        }
        var w = parseInt(r.pw), h = parseInt(r.ph), f = String(r.pfps)
        if (r.pname !== "")
            for (var n = 0; n < profileModel.count; n++) {
                var pn = profileModel.get(n)
                if (pn.name === r.pname && !pn.isAuto && pn.w === w && pn.h === h) return n
            }
        var mi = Backend.profileStore.findMatch(w, h, f)
        if (mi >= 0) return transientProfiles.length + mi
        for (var t = 0; t < transientProfiles.length; t++) {
            var tp = transientProfiles[t]
            if (tp.w === w && tp.h === h && String(tp.fps) === f) return t
        }
        var cur = profileList.currentIndex >= 0 && profileList.currentIndex < profileModel.count
                  ? profileModel.get(profileList.currentIndex).name : ""
        transientProfiles = transientProfiles.concat([makeTransient(w, h, f)])
        rebuildProfiles(cur)
        return transientProfiles.length - 1
    }
    function tlSelect(i) {
        if (i < 0 || i >= tlModel.count) return
        var was = tlLoading
        tlLoading = true
        tlSelected = i
        var r = tlModel.get(i)
        profileList.currentIndex = tlProfileIndexFor(r)
        fitControls.scaling = r.fitS
        fitControls.anchorH = r.fitH
        fitControls.anchorV = r.fitV
        tlTracksEditable = !!(r.isNew && !r.isDup)
        videoTracksSpinBox.value = r.vTracks
        audioTracksSpinBox.value = r.aTracks
        tlLoading = was
    }
    function tlProfilePicked(pi) {
        if (tlSelected < 0 || tlSelected >= tlModel.count) return
        var p = profileModel.get(pi)
        if (!p) return
        var pr = tlProfOf(p)
        tlModel.setProperty(tlSelected, "pw", String(pr.w))
        tlModel.setProperty(tlSelected, "ph", String(pr.h))
        tlModel.setProperty(tlSelected, "pfps", String(pr.fps))
        tlModel.setProperty(tlSelected, "pname", pr.name)
        if (!p.isTransient) Backend.setSetting("timelines/lastProfile", p.name)   // New uses it next time
        tlRefreshInfo(tlSelected)
    }
    // The bottom pane's fit / track edits go to the selected row.
    function tlFitEdited() {
        if (tlLoading || tlSelected < 0 || tlSelected >= tlModel.count) return
        tlModel.setProperty(tlSelected, "fitS", fitControls.scaling)
        tlModel.setProperty(tlSelected, "fitH", fitControls.anchorH)
        tlModel.setProperty(tlSelected, "fitV", fitControls.anchorV)
    }
    function tlTracksEdited() {
        if (tlLoading || tlSelected < 0 || tlSelected >= tlModel.count || !tlRowTracksEditable(tlSelected)) return
        tlModel.setProperty(tlSelected, "vTracks", videoTracksSpinBox.value)
        tlModel.setProperty(tlSelected, "aTracks", audioTracksSpinBox.value)
        tlRefreshInfo(tlSelected)
    }
    // The profile a new timeline gets: the last one picked here, else Automatic.
    function tlNewProfileIndex() {
        var last = String(Backend.getSetting("timelines/lastProfile", ""))
        var auto = 0
        for (var i = 0; i < profileModel.count; i++) {
            var p = profileModel.get(i)
            if (last !== "" && p.name === last && !p.isTransient) return i
            if (p.isAuto) auto = i
        }
        return auto
    }
    function tlProfileText(p) {
        if (!p) return ""
        return (p.isAuto || String(p.w) === "auto") ? "Auto profile" : (p.w + "x" + p.h + " " + p.fps + " fps")
    }
    // "V2 A2 · 12 clips · 03:24 · 1920x1080 25 fps" from a timeline state (null = a new, empty one)
    function tlInfo(state, nv, na, profileText) {
        var clips = state && state.clips ? state.clips : []
        var end = 0
        for (var j = 0; j < clips.length; j++)
            end = Math.max(end, (Number(clips[j].startTime) || 0) + (Number(clips[j].durationSeconds) || 0))
        var mm = Math.floor(end / 60), ss = Math.floor(end % 60)
        var len = (mm < 10 ? "0" : "") + mm + ":" + (ss < 10 ? "0" : "") + ss
        var parts = ["V" + nv + " A" + na, clips.length + (clips.length === 1 ? " clip" : " clips"), len]
        if (profileText !== "") parts.push(profileText)
        return parts.join("  ·  ")
    }
    function tlRefreshInfo(i) {
        var r = tlModel.get(i)
        var parts = String(r.info).split("  ·  ").slice(0, 3)
        parts[0] = "V" + r.vTracks + " A" + r.aTracks
        var pt = tlProfileText({ w: r.pw, h: r.ph, fps: r.pfps })
        if (pt !== "") parts.push(pt)
        tlModel.setProperty(i, "info", parts.join("  ·  "))
    }
    function tlUniqueName(base) {
        var n = tlModel.count + 1
        for (;;) {
            var nm = base + " " + n, used = false
            for (var i = 0; i < tlModel.count; i++) if (tlModel.get(i).name === nm) used = true
            if (!used) return nm
            n++
        }
    }
    function tlActiveRow() {
        for (var i = 0; i < tlModel.count; i++) if (tlModel.get(i).active) return i
        return 0
    }
    function tlNew() {
        tlCounter++
        var npi = tlNewProfileIndex()
        var act = tlModel.count > 0 ? tlModel.get(tlActiveRow()) : null
        var fit = act ? { scaling: act.fitS, anchorH: act.fitH, anchorV: act.fitV }
                      : { scaling: fitControls.scaling, anchorH: fitControls.anchorH, anchorV: fitControls.anchorV }
        tlModel.append(tlRow("new" + tlCounter, tlUniqueName("Timeline"), "", false, true, "",
                             tlProfOf(profileModel.get(npi)), fit, { video: 2, audio: 2 }, null))
        tlSelect(tlModel.count - 1)
    }
    function tlDuplicate() {
        if (tlSelected < 0 || tlSelected >= tlModel.count) return
        var src = tlModel.get(tlSelected)
        tlCounter++
        // tracks: exactly the source's (not editable on the copy)
        tlModel.append({ id: "new" + tlCounter, name: src.name + " copy", comment: src.comment,
                         active: false, isNew: true, isDup: true,
                         srcId: src.srcId !== "" ? src.srcId : (src.isNew ? "" : src.id),
                         pw: src.pw, ph: src.ph, pfps: src.pfps, pname: src.pname,
                         vTracks: src.vTracks, aTracks: src.aTracks,
                         fitS: src.fitS, fitH: src.fitH, fitV: src.fitV, info: src.info })
        tlSelect(tlModel.count - 1)
    }
    // ---- timelines inside each other (editing/NestedTimelines.js) ----
    // The rows as store items (a Duplicate with its source's clips), with the
    // settings from before this dialog.
    function tlNestedItems() {
        var map = new Map(), s = timelineStore
        for (var i = 0; i < tlModel.count; i++) {
            var r = tlModel.get(i), src = s ? s.items.get(r.isNew ? r.srcId : r.id) : null
            map.set(r.id, { id: r.id, name: r.name, settings: src ? src.settings : null, state: src ? src.state : null })
        }
        return map
    }
    // Rows whose size or rate was changed while other rows must have the same:
    // {problem} (cannot be done like this), or {names, keys, from: the changed
    // row's index} of what has to change too; null = nothing to ask.
    function tlConnectedChange() {
        if (isNewProject || !timelineStore) return null
        var map = tlNestedItems(), row = new Map(), i, changed = []
        for (i = 0; i < tlModel.count; i++) {
            var r = tlModel.get(i), old = Nested.canvasOf(map.get(r.id).settings), now = Nested.canvasOf(tlSettingsOf(r))
            row.set(r.id, { index: i, now: now, name: r.name })
            if (old && (!now || !Nested.sameCanvas(old, now))) changed.push(r.id)
        }
        for (i = 0; i < changed.length; i++) {
            var foreign = Nested.connected(timelineStore.items, changed[i]).filter(function(x) { return timelineStore.links.has(x) && timelineStore.items.has(x) })
            if (foreign.length > 0)
                return { problem: "\"" + row.get(changed[i]).name + "\" contains \"" + timelineStore.items.get(foreign[0]).name + "\" of the project \""
                                  + timelineStore.links.get(foreign[0]).projectName + "\", which must have the same size and frame rate and can only be changed there." }
            var all = Nested.connected(map, changed[i]).filter(function(x) { return row.has(x) })
            if (all.length < 2) continue
            var target = row.get(changed[i]).now
            var own = "\"" + row.get(changed[i]).name + "\""
            if (!target) return { problem: own + " is connected to other timelines (one is inside the other), so it needs a fixed size and frame rate, not Automatic." }
            var others = all.filter(function(x) { return !row.get(x).now || !Nested.sameCanvas(row.get(x).now, target) })
            if (others.length === 0) continue
            var clash = others.filter(function(x) { return changed.indexOf(x) >= 0 })
            if (clash.length > 0)
                return { problem: own + " and \"" + row.get(clash[0]).name + "\" are connected (one is inside the other), but you chose different sizes or frame rates for them. Choose the same for both." }
            return { problem: "", name: row.get(changed[i]).name, from: row.get(changed[i]).index, keys: all, others: others,
                     names: others.map(function(x) { return row.get(x).name }), text: Nested.canvasText(target) }
        }
        return null
    }
    property var tlTied: []         // keys changed together in this OK press: one Rescale answer for all

    // The rows' order is the timelines' order everywhere (the store takes it over on OK).
    function tlMove(from, to) {
        if (from === to || from < 0 || to < 0 || from >= tlModel.count || to >= tlModel.count) return
        tlModel.move(from, to, 1)
        tlSelect(to)
    }
    function tlDelete(i) {
        if (tlModel.count <= 1 || i < 0 || i >= tlModel.count) return
        var used = Nested.deleteProblem(tlNestedItems(), tlModel.get(i).id)
        if (used !== "") { connectedDialog.tell("Timeline In Use", used); return }
        var wasActive = tlModel.get(i).active
        tlModel.remove(i)
        if (wasActive) tlModel.setProperty(Math.min(i, tlModel.count - 1), "active", true)
        tlSelect(Math.min(i, tlModel.count - 1))
    }

    // ---- OK: rescale questions + the plan for the store ----------------------

    // {w, h} the row's timeline has NOW (before OK), or null when unknown /
    // "auto" or a brand-new empty timeline. live = it is the timeline on the
    // panel (its numbers are project/*).
    function tlOldSize(r) {
        var s = timelineStore
        var sid = r.isNew ? r.srcId : r.id
        if (!sid || !s || !s.items.has(sid)) return null
        var w, h
        if (sid === s.activeId) {
            w = parseInt(Backend.getSetting("project/width", "auto")); h = parseInt(Backend.getSetting("project/height", "auto"))
        } else {
            var st = s.items.get(sid).settings || {}
            w = parseInt(st.width); h = parseInt(st.height)
        }
        return (w > 0 && h > 0) ? { w: w, h: h, srcId: sid } : null
    }
    // Rows whose frame size changes between two concrete sizes while their
    // clips carry transforms: [{key, name, live, oldW, oldH, newW, newH}].
    function tlRescaleCandidates() {
        var out = []
        var s = timelineStore
        if (isNewProject || !s) return out
        for (var i = 0; i < tlModel.count; i++) {
            var r = tlModel.get(i)
            var o = tlOldSize(r)
            var nw = parseInt(r.pw), nh = parseInt(r.ph)
            if (!o || !(nw > 0 && nh > 0) || (o.w === nw && o.h === nh)) continue
            var live = !r.isNew && r.id === s.activeId
            var n = (o.srcId === s.activeId) ? (transformCountFn ? transformCountFn() : 0)
                                             : s.countStateTransforms(s.items.get(o.srcId).state)
            if (n > 0) out.push({ key: r.id, name: r.name, live: live, oldW: o.w, oldH: o.h, newW: nw, newH: nh })
        }
        return out
    }
    function tlSettingsOf(r) {
        var auto = String(r.pw) === "auto"
        return { width: auto ? "auto" : parseInt(r.pw), height: auto ? "auto" : parseInt(r.ph),
                 fps: auto ? "auto" : String(r.pfps),
                 fit: { scaling: r.fitS, anchorH: r.fitH, anchorV: r.fitV } }
    }
    function tlBuildPlan(rescaleFor) {
        var rows = []
        for (var i = 0; i < tlModel.count; i++) {
            var r = tlModel.get(i)
            var dupOf = (r.isNew && r.srcId !== "" && timelineStore && timelineStore.items.has(r.srcId)) ? r.srcId : ""
            rows.push({ key: r.id, id: r.isNew ? "" : r.id, isNew: r.isNew, dupOf: dupOf,
                        name: r.name, comment: r.comment, settings: tlSettingsOf(r),
                        vTracks: r.vTracks, aTracks: r.aTracks, active: r.active,
                        rescale: rescaleFor[r.id] || null })
        }
        return { rows: rows, liveRescale: rescaleRequest }
    }

    // See loadSettings(): the project's stored project/decoder value and
    // whether the user changed the combo since the dialog opened.
    property string decoderOriginal: ""
    property bool decoderTouched: false

    function decoderComboIndexFor(value) {
        var d = String(value).toLowerCase()
        if (d.includes("nvdec") || d.includes("nvidia")) return 0
        if (d.includes("vaapi")) return 1
        return 2 // "cpu", "avdec_*", unknown
    }

    // Function to load either default or current project settings
    function loadSettings() {
        folderErrorLabel.text = ""
        if (isNewProject) {
            // Load default values for new project
            fileNameField.text = ""
            // Set default location to user's Videos folder
            projectLocationField.text = Backend.getDefaultVideosPath()
            projectNameField.text = ""
            projectDescriptionField.text = ""
            projectNameManuallyEdited = false

            timelinePreviewCombo.currentIndex = 0 // NVIDIA NVDEC
            decoderOriginal = ""
            decoderTouched = false
            videoTracksSpinBox.value = 2
            audioTracksSpinBox.value = 2
            videoThumbnailsCheckBox.checked = true
            audioThumbnailsCheckBox.checked = true
            transientProfiles = []
            rebuildProfiles(Backend.profileStore.allProfiles()[0].name)
            fitControls.scaling = "fill"      // new projects crop to fill by default
            fitControls.anchorH = "center"
            fitControls.anchorV = "center"

            // New project: seed from the GLOBAL proxy defaults (QSettings
            // "proxy/default*", edited in the app-wide Settings dialog) -
            // per-project values don't exist yet.
            loadProxySettings(
                Backend.getSetting("proxy/defaultEnabled", false),
                Backend.getSetting("proxy/defaultPauseDuringPlayback", false),
                Backend.getSetting("proxy/defaultComputeDevice", ""))
        } else {
            // Load current project settings
            fileNameField.text = Backend.getSetting("project/fileName", "")
            projectLocationField.text = Backend.getSetting("project/location", "")
            projectNameField.text = Backend.getSetting("project/name", "")
            projectDescriptionField.text = Backend.getSetting("project/description", "")
            projectNameManuallyEdited = true // Don't auto-update name in edit mode

            // project/decoder holds two vocabularies: the dialog's own ids
            // ("nvdec_h264" / "vaapi_h264" / "avdec_h264") and
            // BackendManager's ("nvidia" / "vaapi" / "cpu", written by New
            // Project / the Kdenlive import via Backend.preferredDecoder).
            // Map both to the combo, and remember the stored value so OK
            // writes it back verbatim unless the user touches the combo.
            decoderOriginal = String(Backend.getSetting("project/decoder", "nvdec_h264"))
            decoderTouched = false
            timelinePreviewCombo.currentIndex = decoderComboIndexFor(decoderOriginal)

            videoTracksSpinBox.value = Backend.getSetting("project/videoTracks", 2)
            audioTracksSpinBox.value = Backend.getSetting("project/audioTracks", 2)
            videoThumbnailsCheckBox.checked = Backend.getSetting("project/videoThumbnails", true)
            audioThumbnailsCheckBox.checked = Backend.getSetting("project/audioThumbnails", true)

            // Load profile setting: select the profile whose numbers equal the
            // project's (custom wins on an exact match). When none does, a
            // transient "Current project (...)" row is shown and selected, so
            // pressing OK can never silently rewrite the project's size.
            var savedWidth = Backend.getSetting("project/width", "auto")
            var savedHeight = Backend.getSetting("project/height", "auto")
            var savedFps = Backend.getSetting("project/fps", "auto")
            transientProfiles = []
            if (savedWidth === "auto" || savedHeight === "auto" || savedFps === "auto") {
                rebuildProfiles(Backend.profileStore.allProfiles()[0].name)
            } else {
                var cw = parseInt(savedWidth), ch = parseInt(savedHeight)
                var cfps = String(savedFps)
                var mi = Backend.profileStore.findMatch(cw, ch, cfps)
                if (mi >= 0) {
                    rebuildProfiles(Backend.profileStore.allProfiles()[mi].name)
                } else {
                    var tp = makeTransient(cw, ch, cfps)
                    transientProfiles = [tp]
                    rebuildProfiles(tp.name)
                }
            }

            fitControls.scaling = String(Backend.getSetting("project/fitScaling", "fit"))
            fitControls.anchorH = String(Backend.getSetting("project/fitAnchorH", "center"))
            fitControls.anchorV = String(Backend.getSetting("project/fitAnchorV", "center"))

            // Existing project: per-project values, each already defaulting
            // to the matching global default the FIRST time this project
            // was ever saved with a Proxy tab present (see save handler).
            loadProxySettings(
                Backend.getSetting("project/proxyEnabled", Backend.getSetting("proxy/defaultEnabled", false)),
                Backend.getSetting("project/proxyPauseDuringPlayback", Backend.getSetting("proxy/defaultPauseDuringPlayback", false)),
                Backend.getSetting("project/proxyComputeDevice", Backend.getSetting("proxy/defaultComputeDevice", "")))
        }

        // plan_home_end_canvasframe.md: app-wide view preference, read in both
        // the new-project and existing-project branches.
        canvasFrameCheckBox.checked = (function(v){ return v === true || String(v) === "true" })(Backend.getSetting("monitor/showCanvasFrame", false))
    }

    // ---- Profile list management (profiles live in Backend.profileStore) ----
    // True after commitSettings() if OK changed project width/height/fps;
    // main.qml reads it in its accepted handler to rebuild a loaded timeline.
    property bool profileChanged: false
    // Set by main.qml: returns how many clips carry a real transform effect.
    property var transformCountFn: null
    // Set by commitSettings() when the user chose "Rescale" for a frame-size
    // change: {oldW, oldH, newW, newH}; main.qml's accepted handler applies it
    // (timelinePanel.rescaleClipTransforms) together with the rebuild.
    property var rescaleRequest: null

    // "rescale" | "keep" per Timelines-tab row id, for this OK press
    // (tlRescaleCandidates() are asked one after the other).
    property var rescaleDecisions: ({})
    // Not-persisted first rows shown when a timeline's numbers match no
    // saved profile ("Current project (...)" for the live project values,
    // "Current timeline (...)" for another timeline's).
    property var transientProfiles: []
    function makeTransient(w, h, fps) {
        var isProject = String(Backend.getSetting("project/width", "")) === String(w)
                        && String(Backend.getSetting("project/height", "")) === String(h)
                        && String(Backend.getSetting("project/fps", "")) === String(fps)
        return {
            name: (isProject ? "Current project (" : "Current timeline (") + w + "x" + h + ", " + fps + ")",
            w: w, h: h, fps: String(fps),
            aspect: Backend.profileStore.aspectLabel(w, h),
            description: (isProject ? "The size and frame rate this project currently uses."
                                    : "The size and frame rate this timeline currently uses.")
                         + " It is not a saved profile - use Duplicate to keep it as a custom profile.",
            isAuto: false, builtin: false, isTransient: true
        }
    }

    function rebuildProfiles(selectName) {
        var all = Backend.profileStore.allProfiles()
        // A transient row that has since become a real profile goes away.
        transientProfiles = transientProfiles.filter(function(tp) {
            return !(Backend.profileStore.findMatch(tp.w, tp.h, tp.fps) >= 0 && selectName !== tp.name)
        })
        profileModel.clear()
        for (var t = 0; t < transientProfiles.length; t++) profileModel.append(transientProfiles[t])
        for (var i = 0; i < all.length; i++) {
            var p = all[i]
            profileModel.append({ name: p.name, w: p.w, h: p.h, fps: String(p.fps), aspect: p.aspect,
                                  description: p.description, isAuto: p.isAuto, builtin: p.builtin,
                                  isTransient: false })
        }
        var idx = 0
        for (var j = 0; j < profileModel.count; j++)
            if (profileModel.get(j).name === selectName) { idx = j; break }
        profileList.currentIndex = idx
    }

    function openProfileEditor(mode, src) {
        profileEditor.mode = mode
        profileEditor.originalName = (mode === "edit" && src) ? src.name : ""
        if (src) {
            profileEditor.nameText = (mode === "edit") ? src.name : Backend.profileStore.uniqueName(src.name)
            profileEditor.widthText = String(src.w)
            profileEditor.heightText = String(src.h)
            profileEditor.fpsValue = String(src.fps)
            profileEditor.descText = src.description || ""
        } else {
            profileEditor.nameText = Backend.profileStore.uniqueName("New profile")
            profileEditor.widthText = "3840"
            profileEditor.heightText = "1600"
            profileEditor.fpsValue = "23.98"
            profileEditor.descText = ""
        }
        profileEditor.open()
    }

    function duplicateSelectedProfile() {
        if (profileList.currentIndex < 0) return
        var src = profileModel.get(profileList.currentIndex)
        if (src.isAuto) return
        var base = src.isTransient ? ("Custom " + src.w + "x" + src.h + " " + src.fps + " fps") : src.name
        var copyName = src.isTransient ? Backend.profileStore.uniqueName(base) : Backend.profileStore.uniqueCopyName(base)
        var err = Backend.profileStore.addCustom({ name: copyName, w: src.w, h: src.h, fps: src.fps,
                                                   description: src.isTransient ? "" : src.description })
        if (err !== "") {
            // e.g. a transient row with an unsupported frame rate: let the
            // user fix it in the editor instead of failing silently.
            openProfileEditor("new", { name: copyName, w: src.w, h: src.h, fps: src.fps, description: "" })
            return
        }
        rebuildProfiles(copyName)
        openProfileEditor("edit", profileModel.get(profileList.currentIndex))
    }

    Dialog {
        id: profileEditor
        objectName: "profileEditor"
        title: mode === "edit" ? "Edit Profile" : "New Profile"
        modal: true
        anchors.centerIn: parent
        closePolicy: Popup.CloseOnEscape

        property string mode: "new"
        property string originalName: ""
        property alias nameText: pfName.text
        property alias widthText: pfWidth.text
        property alias heightText: pfHeight.text
        property string fpsValue: "23.98"
        property alias descText: pfDesc.text
        readonly property string errorText: Backend.profileStore.validate(
            pfName.text, parseInt(pfWidth.text), parseInt(pfHeight.text),
            pfFps.currentIndex >= 0 ? pfFps.currentText : "", originalName)
        readonly property string aspectText: (parseInt(pfWidth.text) > 0 && parseInt(pfHeight.text) > 0)
            ? Backend.profileStore.aspectLabel(parseInt(pfWidth.text), parseInt(pfHeight.text)) : "-"

        onAboutToShow: {
            var m = Backend.profileStore.supportedFps()
            pfFps.model = m
            var i = m.indexOf(Backend.profileStore.normalizeFps(fpsValue))
            pfFps.currentIndex = i   // -1 when unsupported -> Save disabled until chosen
        }

        contentItem: GridLayout {
            columns: 2
            columnSpacing: 10
            rowSpacing: 8
            Label { text: "Name:" }
            TextField { id: pfName; objectName: "pfName"; Layout.preferredWidth: 320; selectByMouse: true }
            Label { text: "Width:" }
            TextField { id: pfWidth; objectName: "pfWidth"; Layout.fillWidth: true; selectByMouse: true; inputMethodHints: Qt.ImhDigitsOnly }
            Label { text: "Height:" }
            TextField { id: pfHeight; objectName: "pfHeight"; Layout.fillWidth: true; selectByMouse: true; inputMethodHints: Qt.ImhDigitsOnly }
            Label { text: "Aspect ratio:" }
            Label { text: profileEditor.aspectText; color: colorHighlight }
            Label { text: "Frame rate:" }
            ComboBox { id: pfFps; objectName: "pfFps"; Layout.fillWidth: true }
            Label { text: "Description:" }
            TextField { id: pfDesc; objectName: "pfDesc"; Layout.fillWidth: true; selectByMouse: true }
            Label {
                objectName: "pfError"
                Layout.columnSpan: 2
                Layout.preferredWidth: 400
                text: profileEditor.errorText
                color: "#ff6b6b"
                wrapMode: Text.WordWrap
                visible: text !== ""
            }
        }

        footer: DialogButtonBox {
            Button {
                objectName: "pfSave"
                text: "Save"
                enabled: profileEditor.errorText === ""
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button { text: "Cancel"; DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }

        onAccepted: {
            var m = { name: pfName.text, w: parseInt(pfWidth.text), h: parseInt(pfHeight.text),
                      fps: pfFps.currentText, description: pfDesc.text }
            var err = (mode === "edit") ? Backend.profileStore.updateCustom(originalName, m)
                                        : Backend.profileStore.addCustom(m)
            if (err !== "") { console.warn("Profile save failed:", err); return }
            projectSettingsWindow.rebuildProfiles(m.name.trim())
            // the new / edited profile is the selected timeline's from now on
            projectSettingsWindow.tlProfilePicked(profileList.currentIndex)
        }
    }

    Dialog {
        id: deleteProfileDialog
        objectName: "deleteProfileDialog"
        title: "Delete Profile"
        modal: true
        anchors.centerIn: parent
        property string profName: profileList.currentIndex >= 0 ? profileModel.get(profileList.currentIndex).name : ""
        contentItem: Label {
            text: "Delete the custom profile \"" + deleteProfileDialog.profName + "\"?\n\nProjects that use these values are not changed."
            wrapMode: Text.WordWrap
        }
        footer: DialogButtonBox {
            Button { objectName: "pfDeleteConfirm"; text: "Delete"; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: "Cancel"; DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: {
            var i = profileList.currentIndex
            var keep = (i > 0) ? profileModel.get(i - 1).name : ""
            Backend.profileStore.removeCustom(profName)
            rebuildProfiles(keep)
            // rows keep their numbers; show the selected row's again
            tlSelect(tlSelected)
        }
    }

    // Shared by both the new-project (global defaults) and existing-project
    // (per-project, falling back to global) branches above. The variant list is
    // not a setting of this dialog (see the proxy variant list).
    function loadProxySettings(enabled, pauseDuringPlayback, computeDevice) {
        proxyEnabledCheckBox.checked = (String(enabled) === "true")   // bool or "true"/"false"

        proxyPauseDuringPlaybackCheckBox.checked = pauseDuringPlayback
        // live per-project state (the missing-proxies prompt's Later turns it on)
        proxyGenerationPausedCheckBox.checked = !isNewProject
            && String(Backend.getSetting("project/proxyGenerationPaused", false)) === "true"

        var deviceIdx = proxyComputeDeviceCombo.deviceTokens.indexOf(computeDevice)
        proxyComputeDeviceCombo.currentIndex = deviceIdx >= 0 ? deviceIdx : 0
        if (isNewProject)
            pxNewList = [{ resolution: String(Backend.getSetting("proxy/defaultTargetResolution", "960x540")),
                           format: String(Backend.getSetting("proxy/defaultFormat", "h264_intra")) }]
        pxRefresh()
    }

    signal accepted()
    // The OK handler changed proxy state that rebuilds the preview: main.qml
    // shows its blocking "switching" overlay and runs the (synchronous)
    // install itself, so the overlay is painted before that work starts.
    signal proxySwitchRequested(string label)
    // A confirmed delete of an existing project's proxy set: main.qml switches the
    // preview to the original first when it is the active one, then deletes.
    signal proxyVariantDeleteRequested(string resolution, string format)
    // Cache tab "Empty" of a proxy set: delete its files but keep it in the list.
    signal proxyVariantEmptyRequested(string resolution, string format)
    signal rejected()

    // Folder dialog for selecting project location
    FolderDialog {
        id: folderDialog
        title: "Select Project Location"
        onAccepted: {
            projectLocationField.text = selectedFolder.toString().replace("file://", "")
        }
    }

    // Kdenlive / Breeze Dark színpaletta
    readonly property color colorBackground: "#31363b"
    readonly property color colorPanel: "#232629" // Listák, beviteli mezők háttere
    readonly property color colorText: "#eff0f1"
    readonly property color colorDisabled: "#7a7c7f"
    readonly property color colorHighlight: "#3daee9" // Kdenlive kék
    readonly property color colorBorder: "#5d6066"

    color: colorBackground

    // Proxy format shortlist, per proxy_build_plan.md B.6 (final decision,
    // 2026-11-03). gbPerHour is the MEASURED (B.4/B.5) rate at the
    // measurement baseline resolution (1920x820, except DNxHR which is
    // pinned to 1920x1080 regardless of the targetResolution setting - its
    // encoder only accepts two fixed resolutions, see B.5). Scaled to the
    // user's actual target resolution in proxyFormatHelperText() below.
    // "estimated" formats have no real Phase-0 measurement behind them -
    // the user explicitly asked for H.265 to be listed without measuring
    // it ("nem kell a h265-öt mérni... majd ha kell később").
    // `ignoresComputeDevice` marks the formats whose encoder ProxyGenerator
    // hardcodes instead of resolving through the device-aware encoder picker
    // (jpegenc / avenc_dnxhd, or no encoder at all for raw) - the Compute
    // device setting below genuinely has no effect on them, so the helper
    // text says so rather than letting the picker imply otherwise. The
    // H.26x labels deliberately no longer name NVENC: which encoder runs is
    // now the Compute device setting's business, not the format's.
    readonly property var proxyFormats: [
        { id: "h264_intra", label: "H.264 all-intra", gbPerHour: 0.9, estimated: false },
        { id: "h264_longgop", label: "H.264 long-GOP", gbPerHour: 7.0, estimated: false },
        { id: "h265_intra", label: "H.265 all-intra", gbPerHour: 3.5, estimated: true },
        { id: "raw_i420", label: "Raw I420 (uncompressed)", gbPerHour: 203.8, estimated: false, ignoresComputeDevice: "no encoder at all" },
        { id: "dnxhr_lb", label: "DNxHR LB", gbPerHour: 16.3, estimated: false, fixedResolution: "1920x1080", ignoresComputeDevice: "fixed CPU encoder" }
    ]
    readonly property var proxyResolutionPresets: ["1920x1080", "1280x720", "960x540", "640x360"]

    // ---- Proxy variant list ----
    // The project's sets (resolution x format), in the order added. Existing project:
    // the list and the stats are live (Backend.proxyVariants() / CacheManager) and
    // Add / generate / delete act at once - they are actions, not settings, so Cancel
    // of this dialog does not undo them. New project: nothing exists on disk yet; the
    // list is a local copy written to the project by OK.
    property var pxNewList: []
    property int pxRevision: 0
    readonly property int pxColDot: 16
    readonly property int pxColName: 230
    readonly property int pxColDisk: 70
    readonly property int pxColBtn: 26
    // the set the preview plays ("<WxH>@<format>", "" = original media); switched in the top bar
    property string pxActiveKey: ""
    function pxRefresh() {
        pxActiveKey = isNewProject ? "" : String(Backend.proxyActiveVariant())
        pxRevision++
    }
    Connections {
        target: Backend.cacheManager
        function onProxyStatsChanged() { projectSettingsWindow.pxRefresh() }
        function onProxyVariantDeleted(res, fmt) { projectSettingsWindow.pxRefresh() }
    }
    Connections {
        target: Backend
        function onProxyInstallationChanged() { projectSettingsWindow.pxRefresh() }
    }
    function pxFormat(id) {
        for (var i = 0; i < proxyFormats.length; i++) if (proxyFormats[i].id === id) return proxyFormats[i]
        return null
    }
    function pxVariantList() { return isNewProject ? pxNewList : Backend.proxyVariants() }
    function pxDeviceToken() { return proxyComputeDeviceCombo.deviceTokens[proxyComputeDeviceCombo.currentIndex] }
    function pxDeviceName(token) {
        if (!token) return ""
        var g = Backend.gpuDevices
        for (var i = 0; i < g.length; i++) if (String(g[i].id).split("-")[0] === token) return g[i].name
        return token
    }
    function pxBytesText(b) {
        if (!(b > 0)) return ""
        if (b >= 1e9) return (b / 1e9).toFixed(1) + " GB"
        return Math.max(1, Math.round(b / 1e6)) + " MB"
    }
    function pxRows() {
        pxRevision
        var rows = []
        var list = pxVariantList()
        for (var i = 0; i < list.length; i++) {
            var v = list[i]
            var fmt = pxFormat(v.format) || { id: v.format, label: v.format, gbPerHour: 0, estimated: false }
            var key = v.resolution + "@" + v.format
            var st = isNewProject ? null : Backend.cacheManager.proxyVariantStats(v.resolution, v.format)
            var sz = pxEstimateGb(fmt, v.resolution)
            rows.push({ key: key, res: v.resolution, fmt: fmt.id, label: fmt.label,
                        sizeNote: fmt.gbPerHour > 0 ? "\u2248 " + sz.toFixed(sz < 10 ? 1 : 0) + " GB/hour" + (fmt.estimated ? " (estimated)" : "") : "",
                        total: st ? st.total : 0, ready: st ? st.ready : 0, generating: st ? st.generating : 0,
                        queued: st ? st.queued : 0, progress: st ? st.progress : 0, failed: st ? st.failed : 0,
                        missing: st ? st.missing : 0, offline: st ? st.offline : 0,
                        device: st ? pxDeviceName(st.device) : "", bytes: st ? st.bytes : 0,
                        disk: st ? pxBytesText(st.bytes) : "",
                        active: key === pxActiveKey })
        }
        return rows
    }
    function pxAddKey(res, fmt) { return (fmt.fixedResolution || res) + "@" + fmt.id }
    // formats that can still be added at this size (not in the list; DNxHR only at its fixed size)
    function pxFreeFormats(res) {
        pxRevision
        var have = {}
        var list = pxVariantList()
        for (var j = 0; j < list.length; j++) have[list[j].resolution + "@" + list[j].format] = true
        var out = []
        for (var i = 0; i < proxyFormats.length; i++) {
            var f = proxyFormats[i]
            if (f.fixedResolution && f.fixedResolution !== res) continue
            if (!have[pxAddKey(res, f)]) out.push(f.id)
        }
        return out
    }
    function pxAddHint(res, fmt) {
        if (!fmt) return ""
        var sz = pxEstimateGb(fmt, res)
        return "\u2248 " + sz.toFixed(sz < 10 ? 1 : 0) + " GB/hour" + (fmt.estimated ? " (estimated)" : "")
    }
    // Adds the set to the project and queues it for every video of the bin.
    function pxAdd(res, fmtId) {
        var f = pxFormat(fmtId)
        if (!f) return false
        var r = f.fixedResolution || res
        if (isNewProject) {
            for (var i = 0; i < pxNewList.length; i++)
                if (pxNewList[i].resolution === r && pxNewList[i].format === fmtId) return false
            pxNewList = pxNewList.concat([{ resolution: r, format: fmtId }])
        } else {
            if (!Backend.addProxyVariant(r, fmtId)) return false      // already in the list
            Backend.cacheManager.generateMissingProxies(r, fmtId, pxDeviceToken())
        }
        pxRefresh()
        return true
    }
    // Confirmed delete of a set (the cache files go too; the active one first switches
    // the preview to the original - main.qml does that and the deletion).
    function pxRemove(key) {
        var parts = key.split("@")
        if (isNewProject) {
            pxNewList = pxNewList.filter(function(v) { return v.resolution + "@" + v.format !== key })
            pxRefresh()
        } else {
            proxyVariantDeleteRequested(parts[0], parts[1])
        }
    }
    function pxGenerateMissing(key) {
        if (isNewProject) return
        var parts = key.split("@")
        Backend.cacheManager.generateMissingProxies(parts[0], parts[1], pxDeviceToken())
        pxRefresh()
    }
    function pxEstimateGb(fmt, res) {
        if (fmt.fixedResolution) return fmt.gbPerHour
        var t = parseResolution(res)
        return fmt.gbPerHour * (t.width * t.height) / (proxyMeasurementBaseline.width * proxyMeasurementBaseline.height)
    }
    function pxStatusText(r) {
        if (isNewProject) return "Generated once the project exists"
        if (r.total === 0) return "No video files in the project"
        if (r.ready === r.total) return "Ready \u00b7 " + r.ready + " / " + r.total + " files"
        var parts = [r.ready + " / " + r.total + " ready"]
        if (r.generating > 0) parts.push("1 generating (" + r.progress + "%)")
        if (r.queued > 0) parts.push(r.queued + " queued")
        var miss = r.missing - r.failed
        if (miss > 0) parts.push(miss + " missing")
        if (r.failed > 0) parts.push(r.failed + " failed")
        return parts.join(" \u00b7 ")
    }
    function pxTotalsText() {
        pxRevision
        var rows = pxRows(), q = 0, miss = 0, bytes = 0
        for (var i = 0; i < rows.length; i++) { q += rows[i].queued + rows[i].generating; miss += rows[i].missing; bytes += rows[i].bytes }
        return rows.length + " proxy set(s) \u00b7 " + q + " file(s) queued \u00b7 " + miss + " missing"
               + (bytes > 0 ? " \u00b7 " + pxBytesText(bytes) + " on disk" : "")
    }

    // Baseline the measured gbPerHour figures were measured at (B.4/B.5's
    // source proxy resolution) - used to scale the estimate to whatever
    // targetResolution the user actually picks.
    readonly property size proxyMeasurementBaseline: Qt.size(1920, 820)

    function parseResolution(token) {
        var parts = token.split("x")
        return Qt.size(parseInt(parts[0]) || 1, parseInt(parts[1]) || 1)
    }

    function proxyFormatHelperText(formatId, targetResolutionToken) {
        var fmt = null
        for (var i = 0; i < proxyFormats.length; i++) {
            if (proxyFormats[i].id === formatId) { fmt = proxyFormats[i]; break }
        }
        if (!fmt) return ""

        var gbPerHour = fmt.gbPerHour
        var note = fmt.estimated ? " (estimated, not yet measured)" : ""
        if (fmt.fixedResolution) {
            note += " · fixed at " + fmt.fixedResolution + ", ignores the resolution setting below"
        } else {
            var target = parseResolution(targetResolutionToken)
            var scale = (target.width * target.height) / (proxyMeasurementBaseline.width * proxyMeasurementBaseline.height)
            gbPerHour = fmt.gbPerHour * scale
        }
        if (fmt.ignoresComputeDevice) {
            note += " · " + fmt.ignoresComputeDevice + ", ignores the compute device setting below"
        }
        return "≈ " + gbPerHour.toFixed(1) + " GB/hour of footage" + note
    }

    // Egyedi stílus komponensek
    component StyledTabButton : TabButton {
        id: control
        contentItem: Text {
            text: control.text
            font.pixelSize: 13
            color: control.checked ? colorText : colorDisabled
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        background: Rectangle {
            color: "transparent"
            // Kék csík alul, ha aktív
            Rectangle {
                width: parent.width
                height: 2
                anchors.bottom: parent.bottom
                color: colorHighlight
                visible: control.checked
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 10
        spacing: 10

        // 1. FÜLEK (TABS)
        TabBar {
            id: tabBar
            Layout.fillWidth: true
            background: Rectangle { color: "transparent" } // Nincs háttér
            
            StyledTabButton { text: "Settings" }
            StyledTabButton { text: "Timelines"; objectName: "timelinesTab" }
            StyledTabButton { text: "Proxy" }
            StyledTabButton { text: "Cache" }
            StyledTabButton { text: "History"; objectName: "historyTabButton" }
        }

        // TARTALOM
        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: tabBar.currentIndex

            // --- SETTINGS TAB (A kép alapján) ---
            Item {
                ColumnLayout {
                    anchors.fill: parent
                    spacing: 15

                    // 0) PROJECT INFO SECTION (File, Name, Description)
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 180
                        color: "transparent"
                        border.color: colorBorder
                        border.width: 1
                        radius: 3

                        GridLayout {
                            anchors.fill: parent
                            anchors.margins: 10
                            columns: 3
                            rowSpacing: 8
                            columnSpacing: 8

                            // File name
                            Label {
                                text: "File name:*"
                                color: colorText
                                Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                            }
                            TextField {
                                id: fileNameField
                                Layout.fillWidth: true
                                placeholderText: "myproject.gpucs"
                                color: colorText
                                Accessible.role: Accessible.EditableText
                                Accessible.name: "File name"
                                background: Rectangle {
                                    color: colorPanel
                                    border.color: colorBorder
                                    radius: 2
                                }
                                onTextChanged: {
                                    // Auto-fill project name if not manually edited
                                    if (!projectSettingsWindow.projectNameManuallyEdited) {
                                        var baseName = text.replace(/\.[^/.]+$/, "")
                                        projectNameField.text = baseName
                                    }
                                }
                            }
                            Item { Layout.preferredWidth: 1 }

                            // Project location
                            Label {
                                text: "Location:*"
                                color: colorText
                                Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                            }
                            TextField {
                                id: projectLocationField
                                Layout.fillWidth: true
                                placeholderText: "/path/to/project"
                                color: colorText
                                Accessible.role: Accessible.EditableText
                                Accessible.name: "Project location"
                                background: Rectangle {
                                    color: colorPanel
                                    border.color: colorBorder
                                    radius: 2
                                }
                            }
                            Button {
                                // Plain ASCII, not an emoji glyph - U+1F4C1
                                // (folder) renders as a missing-glyph box
                                // on systems without a color-emoji font
                                // installed (confirmed on this machine).
                                text: "..."
                                Accessible.name: "Choose project location"
                                Layout.preferredWidth: 40
                                background: Rectangle {
                                    color: "#4d5057"
                                    radius: 2
                                }
                                contentItem: Text {
                                    text: parent.text
                                    color: colorText
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                onClicked: {
                                    // Set the dialog to start from the current location
                                    if (projectLocationField.text) {
                                        folderDialog.currentFolder = "file://" + projectLocationField.text
                                    }
                                    folderDialog.open()
                                }
                            }

                            // Project name
                            Label {
                                text: "Project name:*"
                                color: colorText
                                Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                            }
                            TextField {
                                id: projectNameField
                                Layout.fillWidth: true
                                Layout.columnSpan: 2
                                placeholderText: "My Project"
                                color: colorText
                                Accessible.role: Accessible.EditableText
                                Accessible.name: "Project name"
                                background: Rectangle {
                                    color: colorPanel
                                    border.color: colorBorder
                                    radius: 2
                                }
                                onTextEdited: {
                                    projectSettingsWindow.projectNameManuallyEdited = true
                                }
                            }

                            // Resolved project folder (new projects only).
                            // "Location" is the PARENT folder the user
                            // browses to; the project gets its own
                            // dedicated subfolder inside it so its
                            // .cache/ is never shared with an unrelated
                            // project (see CacheManager::initialize()).
                            Label {
                                text: "Project folder:"
                                color: colorText
                                visible: projectSettingsWindow.isNewProject
                                Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.columnSpan: 2
                                visible: projectSettingsWindow.isNewProject
                                spacing: 2

                                Label {
                                    id: resolvedFolderLabel
                                    Layout.fillWidth: true
                                    elide: Text.ElideMiddle
                                    font.pixelSize: 11

                                    property bool conflict: projectSettingsWindow.isNewProject
                                        && projectLocationField.text.trim() !== ""
                                        && projectNameField.text.trim() !== ""
                                        && Backend.projectFolderWouldConflict(
                                               projectLocationField.text, projectNameField.text)

                                    color: conflict ? "#e74c3c" : colorText
                                    text: {
                                        if (!projectSettingsWindow.isNewProject) return ""
                                        if (projectLocationField.text.trim() === "") return "—"
                                        if (projectNameField.text.trim() === "") return "—"
                                        var p = Backend.resolveProjectFolderPath(
                                            projectLocationField.text, projectNameField.text)
                                        return conflict ? (p + "  (already exists)") : p
                                    }
                                }
                                Label {
                                    id: folderErrorLabel
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    color: "#e74c3c"
                                    font.pixelSize: 11
                                    visible: text !== ""
                                    text: ""
                                }
                            }

                            // Description
                            Label {
                                text: "Description:"
                                color: colorText
                                Layout.alignment: Qt.AlignRight | Qt.AlignTop
                                Layout.topMargin: 5
                            }
                            TextArea {
                                id: projectDescriptionField
                                Layout.fillWidth: true
                                Layout.columnSpan: 2
                                Layout.preferredHeight: 50
                                placeholderText: "Optional project description..."
                                color: colorText
                                wrapMode: TextArea.Wrap
                                background: Rectangle {
                                    color: colorPanel
                                    border.color: colorBorder
                                    radius: 2
                                }
                            }
                        }
                    }

                    Rectangle { height: 1; Layout.fillWidth: true; color: colorBorder }

                    GridLayout {
                        columns: 2
                        rowSpacing: 10
                        columnSpacing: 15
                        Layout.fillWidth: true

                        // Thumbnails (project level)
                        Label { text: "Thumbnails:"; color: colorText; Layout.alignment: Qt.AlignRight }
                        RowLayout {
                            spacing: 20
                            CheckBox {
                                id: videoThumbnailsCheckBox
                                text: "Video"
                                checked: true
                                contentItem: Text { text: parent.text; color: colorText; leftPadding: parent.indicator.width + 4 }
                            }
                            CheckBox {
                                id: audioThumbnailsCheckBox
                                text: "Audio"
                                checked: true
                                contentItem: Text { text: parent.text; color: colorText; leftPadding: parent.indicator.width + 4 }
                            }
                        }

                        // Canvas frame (app-wide view preference, not per timeline)
                        Label { text: "Monitor:"; color: colorText; Layout.alignment: Qt.AlignRight | Qt.AlignTop }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            // plan_home_end_canvasframe.md: moved here from the
                            // monitor's control row. The stored key stays
                            // monitor/showCanvasFrame (app-wide view preference,
                            // not part of the project JSON).
                            CheckBox {
                                id: canvasFrameCheckBox
                                objectName: "canvasFrameCheckBox"
                                text: "Show dashed canvas frame in the monitor"
                                contentItem: Text { text: parent.text; color: colorText; leftPadding: parent.indicator.width + 4 }
                            }
                            Label {
                                text: "The area around the picture is always dark grey, so the canvas edge shows. This adds a blue/green dashed outline at the edge, for very dark pictures. Only with the GL video output."
                                color: colorDisabled
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                                Layout.fillWidth: true
                            }
                        }

                        // Timeline Preview
                        Label { text: "Timeline Preview:"; color: colorText; Layout.alignment: Qt.AlignRight }
                        RowLayout {
                            Layout.fillWidth: true
                            ComboBox {
                                id: timelinePreviewCombo
                                model: [
                                    "NVIDIA NVDEC (Hardware)",
                                    "VA-API (Hardware)",
                                    "Software (CPU)"
                                ]
                                currentIndex: 0
                                onActivated: projectSettingsWindow.decoderTouched = true
                                Layout.fillWidth: true
                                Layout.preferredHeight: 30
                                contentItem: Text {
                                    text: parent.displayText
                                    color: colorText
                                    verticalAlignment: Text.AlignVCenter
                                    leftPadding: 8
                                }
                                background: Rectangle {
                                    color: colorPanel
                                    border.color: colorBorder
                                    radius: 2
                                }
                            }
                        }
                    }
                    Item { Layout.fillHeight: true }   // pack the Settings tab to the top
                }
            }

            // --- TIMELINES TAB ---
            Item {
                SplitView {
                    id: tlSplit
                    objectName: "tlSplit"
                    anchors.fill: parent
                    orientation: Qt.Vertical
                    handle: Rectangle {
                        implicitHeight: 7
                        color: SplitHandle.pressed ? colorHighlight : (SplitHandle.hovered ? "#4d5057" : "transparent")
                        Rectangle { anchors.centerIn: parent; width: 40; height: 3; radius: 1.5; color: colorBorder }
                    }

                    // ---- top: the timelines + notes of the selected one
                    ColumnLayout {
                        id: tlTop
                        objectName: "tlTop"
                        SplitView.preferredHeight: 270
                        SplitView.minimumHeight: 270    // list and its buttons + notes (>=60) + labels: never overlapped
                        clip: true
                        spacing: 6

                        Label { text: "Timelines"; color: colorText; font.bold: true }
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            spacing: 8
                            Rectangle {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.minimumHeight: 110
                                color: colorPanel
                                border.color: colorBorder
                                radius: 3
                                ListView {
                                    id: tlList
                                    objectName: "tlList"
                                    anchors.fill: parent
                                    anchors.margins: 2
                                    clip: true
                                    model: tlModel
                                    currentIndex: projectSettingsWindow.tlSelected
                                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                                    delegate: Rectangle {
                                        width: ListView.view.width
                                        height: rowCol.implicitHeight + 8
                                        color: index === projectSettingsWindow.tlSelected ? "#2d5d7b" : "transparent"
                                        MouseArea { anchors.fill: parent; onClicked: projectSettingsWindow.tlSelect(index) }
                                        RowLayout {
                                            anchors.fill: parent
                                            anchors.leftMargin: 6
                                            anchors.rightMargin: 4
                                            spacing: 6
                                            // grip: drag the row to another place
                                            Text {
                                                text: "\u2261"
                                                color: "#aeb4bd"
                                                font.pixelSize: 18
                                                visible: tlModel.count > 1
                                                Layout.preferredWidth: 14
                                                Layout.alignment: Qt.AlignVCenter
                                                MouseArea {
                                                    objectName: "tlGrip_" + index
                                                    anchors.fill: parent
                                                    anchors.margins: -5
                                                    hoverEnabled: true
                                                    preventStealing: true
                                                    cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                                                    ToolTip.visible: containsMouse && !pressed
                                                    ToolTip.delay: 600
                                                    ToolTip.text: "Drag to change the order"
                                                    onPressed: projectSettingsWindow.tlSelect(index)
                                                    onPositionChanged: function(mouse) {
                                                        if (!pressed) return
                                                        var y = mapToItem(tlList.contentItem, mouse.x, mouse.y).y
                                                        var to = tlList.indexAt(10, y), row = to >= 0 ? tlList.itemAtIndex(to) : null
                                                        if (!row || to === index) return
                                                        // past its middle (rows differ in height: else they would swap back)
                                                        var mid = row.y + row.height / 2
                                                        if (to > index ? y > mid : y < mid) projectSettingsWindow.tlMove(index, to)
                                                    }
                                                }
                                            }
                                            Text {
                                                text: model.active ? "\u25CF" : ""
                                                color: colorHighlight
                                                Layout.preferredWidth: 12
                                                Layout.alignment: Qt.AlignTop
                                                Layout.topMargin: 8
                                                ToolTip.visible: model.active && activeMa.containsMouse
                                                ToolTip.text: "Active timeline"
                                                MouseArea { id: activeMa; anchors.fill: parent; hoverEnabled: true }
                                            }
                                            ColumnLayout {
                                                id: rowCol
                                                Layout.fillWidth: true
                                                spacing: 0
                                                TextField {
                                                    objectName: "tlName_" + index
                                                    Layout.fillWidth: true
                                                    Layout.preferredHeight: 26
                                                    text: model.name
                                                    color: colorText
                                                    font.bold: true
                                                    selectByMouse: true
                                                    leftPadding: 4
                                                    background: Rectangle { color: "transparent"; border.color: parent.activeFocus ? colorHighlight : "transparent"; radius: 2 }
                                                    onActiveFocusChanged: if (activeFocus) projectSettingsWindow.tlSelect(index)
                                                    onTextEdited: tlModel.setProperty(index, "name", text)
                                                    onAccepted: focus = false      // Enter ends the editing
                                                }
                                                // the beginning of the notes (one line)
                                                Text {
                                                    Layout.fillWidth: true
                                                    leftPadding: 4
                                                    visible: model.comment !== ""
                                                    text: model.comment.split("\n")[0]
                                                    elide: Text.ElideRight
                                                    color: colorText
                                                    opacity: 0.8
                                                    font.italic: true
                                                    font.pixelSize: 11
                                                }
                                                // basic facts: tracks, clips, length, profile
                                                Text {
                                                    objectName: "tlInfo_" + index
                                                    Layout.fillWidth: true
                                                    leftPadding: 4
                                                    bottomPadding: 2
                                                    text: model.info
                                                    elide: Text.ElideRight
                                                    color: "#aeb4bd"
                                                    font.pixelSize: 11
                                                }
                                            }
                                            ToolButton {
                                                objectName: "tlDelete_" + index
                                                text: "\u2715"
                                                Layout.alignment: Qt.AlignTop
                                                enabled: tlModel.count > 1
                                                opacity: enabled ? 1.0 : 0.35
                                                Layout.preferredWidth: 28
                                                Layout.preferredHeight: 26
                                                ToolTip.visible: hovered
                                                ToolTip.text: tlModel.count > 1 ? "Delete this timeline" : "The last timeline cannot be deleted"
                                                onClicked: projectSettingsWindow.tlDelete(index)
                                            }
                                        }
                                    }
                                }
                            }
                            ColumnLayout {
                                Layout.alignment: Qt.AlignTop
                                Layout.fillWidth: false
                                Layout.preferredWidth: 110
                                Layout.maximumWidth: 110
                                spacing: 6
                                Button { objectName: "tlNewBtn"; text: "New"; Layout.fillWidth: true; onClicked: projectSettingsWindow.tlNew() }
                                Button { objectName: "tlDuplicateBtn"; text: "Duplicate"; Layout.fillWidth: true; onClicked: projectSettingsWindow.tlDuplicate() }
                                Button {
                                    objectName: "tlDeleteBtn"; text: "Delete"; Layout.fillWidth: true
                                    enabled: tlModel.count > 1
                                    onClicked: projectSettingsWindow.tlDelete(projectSettingsWindow.tlSelected)
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Repeater {
                                        model: [{ name: "tlUpBtn", sign: "\u25B2", step: -1, tip: "Move up in the order" },
                                                { name: "tlDownBtn", sign: "\u25BC", step: 1, tip: "Move down in the order" }]
                                        Button {
                                            required property var modelData
                                            readonly property int to: projectSettingsWindow.tlSelected + modelData.step
                                            objectName: modelData.name
                                            text: modelData.sign
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            enabled: to >= 0 && to < tlModel.count
                                            ToolTip.visible: hovered
                                            ToolTip.text: modelData.tip
                                            onClicked: projectSettingsWindow.tlMove(projectSettingsWindow.tlSelected, to)
                                        }
                                    }
                                }
                            }
                        }

                        // Notes of the selected timeline (the timeline combo's tooltip)
                        Label { text: "Notes"; color: colorText; font.bold: true }
                        ScrollView {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 90
                            Layout.minimumHeight: 60
                            clip: true
                            TextArea {
                                id: tlNotes
                                objectName: "tlNotes"
                                placeholderText: "Notes about this timeline (shown in the timeline selector's tooltip)..."
                                color: colorText
                                wrapMode: TextArea.Wrap
                                selectByMouse: true
                                text: projectSettingsWindow.tlSelected >= 0 && projectSettingsWindow.tlSelected < tlModel.count
                                      ? tlModel.get(projectSettingsWindow.tlSelected).comment : ""
                                onTextChanged: if (activeFocus && projectSettingsWindow.tlSelected >= 0)
                                                   tlModel.setProperty(projectSettingsWindow.tlSelected, "comment", text)
                                background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 2 }
                            }
                        }
                    }

                    // ---- bottom: profile, clip fitting and tracks of the selected timeline;
                    // scrolls when the divider makes it smaller than its content
                    ScrollView {
                        id: tlBottom
                        objectName: "tlBottom"
                        SplitView.fillHeight: true
                        SplitView.minimumHeight: 120
                        clip: true
                        contentWidth: availableWidth
                      ColumnLayout {
                        width: tlBottom.availableWidth
                        spacing: 8

                        // B) PROFILE SELECTION (Középső nagy blokk)
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            spacing: 5

                            Label {
                                text: "Profile (frame size / frame rate) of the selected timeline"
                                color: colorText
                                font.bold: true
                                Layout.alignment: Qt.AlignHCenter
                                Layout.topMargin: 14
                            }

                            // Kis térköz
                            Item { Layout.preferredHeight: 12 }

                            // Lista és Részletek SplitView
                            Rectangle {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.minimumHeight: 240
                                Layout.preferredHeight: 240
                                color: "transparent"
                                border.color: colorBorder
                            
                                RowLayout {
                                    anchors.fill: parent
                                    spacing: 0

                                    // Left side: profile list + management buttons
                                    ColumnLayout {
                                        Layout.fillHeight: true
                                        Layout.fillWidth: false
                                        Layout.preferredWidth: parent.width * 0.6
                                        Layout.maximumWidth: parent.width * 0.6
                                        spacing: 4

                                    ListView {
                                        id: profileList
                                        Layout.fillHeight: true
                                        Layout.fillWidth: true
                                        clip: true
                                        model: ListModel { id: profileModel }

                                        delegate: Rectangle {
                                            width: ListView.view.width
                                            height: 25
                                            color: ListView.isCurrentItem ? "#2d5d7b" : "transparent"

                                            Text {
                                                anchors.verticalCenter: parent.verticalCenter
                                                anchors.left: parent.left
                                                anchors.leftMargin: 5
                                                anchors.right: tagText.left
                                                anchors.rightMargin: 4
                                                elide: Text.ElideRight
                                                text: model.name
                                                color: model.isTransient ? colorHighlight : colorText
                                                font.pixelSize: 12
                                                font.italic: model.isTransient
                                            }
                                            Text {
                                                id: tagText
                                                anchors.verticalCenter: parent.verticalCenter
                                                anchors.right: parent.right
                                                anchors.rightMargin: 6
                                                visible: !model.builtin && !model.isTransient
                                                text: "custom"
                                                color: colorHighlight
                                                font.pixelSize: 10
                                            }
                                            MouseArea {
                                                anchors.fill: parent
                                                onClicked: { profileList.currentIndex = index; projectSettingsWindow.tlProfilePicked(index) }
                                            }
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.margins: 4
                                        spacing: 4
                                        property var sel: profileList.currentIndex >= 0 ? profileModel.get(profileList.currentIndex) : null
                                        property bool selAuto: sel ? sel.isAuto : true
                                        property bool selEditable: sel ? (!sel.builtin && !sel.isTransient) : false
                                        Button {
                                            id: newProfileBtn; objectName: "profileNewBtn"
                                            text: "New..."; Layout.fillWidth: true
                                            onClicked: projectSettingsWindow.openProfileEditor("new", null)
                                        }
                                        Button {
                                            id: dupProfileBtn; objectName: "profileDuplicateBtn"
                                            text: "Duplicate"; Layout.fillWidth: true
                                            enabled: !parent.selAuto
                                            onClicked: projectSettingsWindow.duplicateSelectedProfile()
                                        }
                                        Button {
                                            id: editProfileBtn; objectName: "profileEditBtn"
                                            text: "Edit..."; Layout.fillWidth: true
                                            enabled: parent.selEditable
                                            onClicked: projectSettingsWindow.openProfileEditor("edit", profileModel.get(profileList.currentIndex))
                                        }
                                        Button {
                                            id: deleteProfileBtn; objectName: "profileDeleteBtn"
                                            text: "Delete"; Layout.fillWidth: true
                                            enabled: parent.selEditable
                                            onClicked: deleteProfileDialog.open()
                                        }
                                    }
                                    }

                                    // Elválasztó
                                    Rectangle { width: 1; Layout.fillHeight: true; color: colorBorder }

                                    // Jobb oldal: Részletek
                                    Rectangle {
                                        Layout.fillHeight: true
                                        Layout.fillWidth: true
                                        color: colorPanel
                                    
                                        ColumnLayout {
                                            anchors.fill: parent
                                            anchors.margins: 10
                                            spacing: 5

                                            property var currentProfile: profileList.currentIndex >= 0 ? profileModel.get(profileList.currentIndex) : null

                                            Label { text: "Video Settings"; font.bold: true; color: colorText }
                                            Rectangle { height: 1; Layout.fillWidth: true; color: colorBorder }

                                            // Automatic mode explanation
                                            Label {
                                                visible: parent.currentProfile && parent.currentProfile.isAuto
                                                text: "Profile will be automatically determined from the first video file added to the project."
                                                color: colorText
                                                font.pixelSize: 11
                                                wrapMode: Text.WordWrap
                                                Layout.fillWidth: true
                                                Layout.topMargin: 10
                                            }

                                            // Manual profile details
                                            ColumnLayout {
                                                visible: parent.currentProfile && !parent.currentProfile.isAuto
                                                spacing: 5
                                                Layout.fillWidth: true

                                                Label {
                                                    text: parent.parent.currentProfile ? ("Frame size: " + parent.parent.currentProfile.w + " x " + parent.parent.currentProfile.h) : "Frame size: -"
                                                    color: colorText
                                                    font.pixelSize: 11
                                                }
                                                Label {
                                                    text: parent.parent.currentProfile ? ("Frame rate: " + parent.parent.currentProfile.fps + " fps") : "Frame rate: -"
                                                    color: colorText
                                                    font.pixelSize: 11
                                                }
                                                Label { text: "Pixel aspect ratio: 1.0"; color: colorText; font.pixelSize: 11 }
                                                Label {
                                                    text: parent.parent.currentProfile ? ("Display aspect ratio: " + parent.parent.currentProfile.aspect) : "Display aspect ratio: -"
                                                    color: colorText
                                                    font.pixelSize: 11
                                                }
                                                Label { text: "Color space: ITU-R 709"; color: colorText; font.pixelSize: 11 }
                                                Label { text: "Interlaced: no"; color: colorText; font.pixelSize: 11 }
                                                Label {
                                                    visible: parent.parent.currentProfile && parent.parent.currentProfile.description !== ""
                                                    text: parent.parent.currentProfile ? parent.parent.currentProfile.description : ""
                                                    color: colorDisabled
                                                    font.pixelSize: 11
                                                    wrapMode: Text.WordWrap
                                                    Layout.fillWidth: true
                                                    Layout.topMargin: 8
                                                }
                                            }

                                            Item { Layout.fillHeight: true } // Kitöltés
                                        }
                                    }
                                }
                            }
                        }

                        // Clip fitting of this timeline (how a newly added clip is placed in the frame)
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: fitGroupCol.implicitHeight + 16
                            color: "transparent"
                            border.color: colorBorder
                            radius: 3

                            ColumnLayout {
                                id: fitGroupCol
                                anchors.fill: parent
                                anchors.margins: 8
                                spacing: 4
                                Label {
                                    text: "Clip fitting - how a newly added clip is placed in the frame"
                                    color: colorText
                                    font.bold: true
                                    font.pixelSize: 11
                                }
                                FitControls {
                                    id: fitControls
                                    objectName: "fitControls"
                                    // edits go to the selected timeline row
                                    onScalingChanged: projectSettingsWindow.tlFitEdited()
                                    onAnchorHChanged: projectSettingsWindow.tlFitEdited()
                                    onAnchorVChanged: projectSettingsWindow.tlFitEdited()
                                    Layout.fillWidth: true
                                    textColor: colorText
                                    dimColor: colorDisabled
                                    panelColor: colorPanel
                                    borderColor: colorBorder
                                }

                            }
                        }


                        // Track counts of this timeline
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 40
                            RowLayout {
                                spacing: 8
                                // on the row: a disabled spin box gets no hover
                                HoverHandler { id: tracksHoverv }
                                Label { text: "Video tracks:"; color: colorText }
                                SpinBox {
                                    id: videoTracksSpinBox
                                    objectName: "tlVideoTracks"
                                    value: 2
                                    editable: true
                                    // only a timeline made with New (tlTracksTip())
                                    enabled: projectSettingsWindow.tlTracksEditable
                                    opacity: enabled ? 1.0 : 0.6
                                    onValueChanged: projectSettingsWindow.tlTracksEdited()
                                    ToolTip.visible: tracksHoverv.hovered
                                    ToolTip.text: projectSettingsWindow.tlTracksTip()
                                    Layout.preferredHeight: 30
                                    to: 99                      // two digits at most
                                    Layout.preferredWidth: 62   // room for "99" + the arrows
                                    leftPadding: 4
                                    rightPadding: up.indicator ? up.indicator.width + 6 : 26
                                    contentItem: TextInput {
                                        text: parent.value
                                        color: colorText
                                        verticalAlignment: Qt.AlignVCenter
                                        horizontalAlignment: Qt.AlignRight
                                        readOnly: true
                                    }
                                    background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 2 }
                                }
                            }
                            RowLayout {
                                spacing: 8
                                // on the row: a disabled spin box gets no hover
                                HoverHandler { id: tracksHovera }
                                Label { text: "Audio tracks:"; color: colorText }
                                SpinBox {
                                    id: audioTracksSpinBox
                                    objectName: "tlAudioTracks"
                                    value: 2
                                    editable: true
                                    // only a timeline made with New (tlTracksTip())
                                    enabled: projectSettingsWindow.tlTracksEditable
                                    opacity: enabled ? 1.0 : 0.6
                                    onValueChanged: projectSettingsWindow.tlTracksEdited()
                                    ToolTip.visible: tracksHovera.hovered
                                    ToolTip.text: projectSettingsWindow.tlTracksTip()
                                    Layout.preferredHeight: 30
                                    to: 99                      // two digits at most
                                    Layout.preferredWidth: 62   // room for "99" + the arrows
                                    leftPadding: 4
                                    rightPadding: up.indicator ? up.indicator.width + 6 : 26
                                    contentItem: TextInput {
                                        text: parent.value
                                        color: colorText
                                        verticalAlignment: Qt.AlignVCenter
                                        horizontalAlignment: Qt.AlignRight
                                        readOnly: true
                                    }
                                    background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 2 }
                                }
                            }
                            Item { Layout.fillWidth: true }
                        }
                      }
                    }
                }
            }

            // --- PROXY TAB ---
            Item {
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 14

                    CheckBox {
                        id: proxyEnabledCheckBox
                        text: "Enable proxy editing for this project"
                        checked: false
                        contentItem: Text { text: parent.text; color: colorText; leftPadding: parent.indicator.width + 4 }
                    }

                    // ---- proxy variants (resolution x format) of the project; per-row "generate missing" and delete.
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        spacing: 4
                        enabled: proxyEnabledCheckBox.checked
                        opacity: enabled ? 1.0 : 0.5

                        RowLayout {
                            Layout.fillWidth: true
                            Label { text: "Proxy variants"; color: colorText; font.bold: true }
                            Label {
                                textFormat: Text.StyledText
                                text: "  \u2013 <font color='#5ccf6a'>\u25cf</font> = active proxy (the one the preview plays; switched in the top bar)"
                                color: colorDisabled; font.pixelSize: 11
                            }
                            Item { Layout.fillWidth: true }
                        }
                        // add a variant: size (a bounding box) + format, then Add
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            ComboBox {
                                id: pxAddRes
                                objectName: "pxAddRes"
                                Layout.preferredWidth: 130
                                Layout.preferredHeight: 30
                                model: proxyResolutionPresets
                                currentIndex: 2
                                contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8 }
                                background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 2 }
                            }
                            // Fits INSIDE the box, preserving the source's aspect ratio -
                            // drone/action-cam material isn't always 16:9 (proxy_build_plan.md F.1).
                            Label { text: "(fits inside, keeps aspect ratio)"; color: colorDisabled; font.pixelSize: 11 }
                            ComboBox {
                                id: pxAddFmt
                                objectName: "pxAddFmt"
                                Layout.preferredWidth: 220
                                Layout.preferredHeight: 30
                                // only the formats not in the list yet at this size
                                property var ids: pxFreeFormats(proxyResolutionPresets[pxAddRes.currentIndex])
                                model: ids.length ? ids.map(function(id) { return pxFormat(id).label }) : ["(all formats added)"]
                                enabled: ids.length > 0
                                contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8 }
                                background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 2 }
                            }
                            Button {
                                id: pxAddBtn
                                objectName: "pxAddBtn"
                                text: "Add proxy format"
                                Layout.preferredHeight: 30
                                enabled: pxAddFmt.ids.length > 0
                                onClicked: pxAdd(proxyResolutionPresets[pxAddRes.currentIndex], pxAddFmt.ids[pxAddFmt.currentIndex])
                            }
                            Text {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                font.pixelSize: 11
                                color: colorDisabled
                                text: pxAddFmt.ids.length
                                      ? pxAddHint(proxyResolutionPresets[pxAddRes.currentIndex], pxFormat(pxAddFmt.ids[pxAddFmt.currentIndex]))
                                      : ""
                            }
                        }
                        // header (same fixed columns as the rows)
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 6
                            Layout.rightMargin: 6
                            spacing: 8
                            Item { Layout.preferredWidth: pxColDot; Layout.minimumWidth: pxColDot; Layout.maximumWidth: pxColDot }
                            Text { text: "Resolution \u00b7 format"; color: colorDisabled; font.pixelSize: 11
                                   Layout.preferredWidth: pxColName; Layout.minimumWidth: pxColName; Layout.maximumWidth: pxColName }
                            Text { text: "Progress"; color: colorDisabled; font.pixelSize: 11; Layout.fillWidth: true }
                            Text { text: "On disk"; color: colorDisabled; font.pixelSize: 11; horizontalAlignment: Text.AlignRight
                                   Layout.preferredWidth: pxColDisk; Layout.minimumWidth: pxColDisk; Layout.maximumWidth: pxColDisk }
                            Item { Layout.preferredWidth: pxColBtn * 2 + 4; Layout.minimumWidth: pxColBtn * 2 + 4; Layout.maximumWidth: pxColBtn * 2 + 4 }
                        }
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: 150
                            color: colorPanel
                            border.color: colorBorder
                            ListView {
                                id: pxList
                                objectName: "pxList"
                                anchors.fill: parent
                                anchors.margins: 1
                                clip: true
                                model: pxRows()
                                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                                delegate: Rectangle {
                                    width: pxList.width
                                    height: 46
                                    color: index % 2 ? "#262a30" : "transparent"
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 6
                                        anchors.rightMargin: 6
                                        spacing: 8
                                        // active proxy dot (marked only; switched in the top bar)
                                        Item {
                                            Layout.preferredWidth: pxColDot; Layout.minimumWidth: pxColDot; Layout.maximumWidth: pxColDot
                                            Layout.fillHeight: true
                                            Rectangle {
                                                objectName: "pxActiveDot"
                                                anchors.centerIn: parent
                                                visible: modelData.active
                                                width: 10; height: 10; radius: 5
                                                color: "#5ccf6a"
                                                MouseArea { id: pxDotMa; anchors.fill: parent; anchors.margins: -4; hoverEnabled: true }
                                                ToolTip.visible: pxDotMa.containsMouse
                                                ToolTip.text: "Active proxy"
                                            }
                                        }
                                        ColumnLayout {
                                            Layout.preferredWidth: pxColName; Layout.minimumWidth: pxColName; Layout.maximumWidth: pxColName
                                            spacing: 1
                                            Text { text: modelData.res + "  \u00b7  " + modelData.label; color: colorText; font.bold: modelData.active
                                                   elide: Text.ElideRight; Layout.fillWidth: true }
                                            Text { text: modelData.sizeNote; color: colorDisabled; font.pixelSize: 10; elide: Text.ElideRight; Layout.fillWidth: true }
                                        }
                                        // progress: left aligned
                                        Item {
                                            Layout.fillWidth: true
                                            Layout.fillHeight: true
                                            Column {
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                anchors.verticalCenter: parent.verticalCenter
                                                spacing: 3
                                                Text {
                                                    width: parent.width
                                                    horizontalAlignment: Text.AlignLeft
                                                    elide: Text.ElideRight
                                                    font.pixelSize: 11
                                                    color: modelData.failed > 0 ? "#e07a5f"
                                                         : (modelData.ready === modelData.total && modelData.total > 0 ? "#7bc47f" : "#c8ccd2")
                                                    text: pxStatusText(modelData)
                                                }
                                                Rectangle {
                                                    width: parent.width
                                                    height: 4
                                                    radius: 2
                                                    color: "#3a3f47"
                                                    Rectangle {
                                                        height: parent.height; radius: 2
                                                        width: modelData.total > 0 ? parent.width * modelData.ready / modelData.total : 0
                                                        color: modelData.ready === modelData.total ? "#7bc47f" : colorHighlight
                                                    }
                                                }
                                                Text {
                                                    visible: modelData.device !== ""
                                                    width: parent.width
                                                    text: "\u25b6 " + modelData.device
                                                    color: colorDisabled
                                                    font.pixelSize: 10
                                                    elide: Text.ElideRight
                                                }
                                            }
                                        }
                                        Text {
                                            Layout.preferredWidth: pxColDisk; Layout.minimumWidth: pxColDisk; Layout.maximumWidth: pxColDisk
                                            horizontalAlignment: Text.AlignRight
                                            text: modelData.disk
                                            color: colorText
                                            font.pixelSize: 11
                                        }
                                        // generate missing (fixed column; disabled when nothing is missing)
                                        Item {
                                            Layout.preferredWidth: pxColBtn; Layout.minimumWidth: pxColBtn; Layout.maximumWidth: pxColBtn
                                            Layout.fillHeight: true
                                            ToolButton {
                                                objectName: "pxGenerate"
                                                anchors.centerIn: parent
                                                width: pxColBtn; height: pxColBtn
                                                enabled: modelData.missing > 0
                                                onClicked: pxGenerateMissing(modelData.key)
                                                ToolTip.visible: hovered
                                                ToolTip.text: modelData.missing > 0
                                                    ? "Generate missing proxies (" + modelData.missing + ")"
                                                    : "Nothing missing"
                                                contentItem: Text {
                                                    text: "\u27f3"
                                                    font.pixelSize: 16
                                                    color: parent.enabled ? colorHighlight : "#555a62"
                                                    horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                                                }
                                            }
                                        }
                                        // remove the set (asks first)
                                        Item {
                                            Layout.preferredWidth: pxColBtn; Layout.minimumWidth: pxColBtn; Layout.maximumWidth: pxColBtn
                                            Layout.fillHeight: true
                                            ToolButton {
                                                objectName: "pxRemove"
                                                anchors.centerIn: parent
                                                width: pxColBtn; height: pxColBtn
                                                onClicked: pxRemoveDialog.ask(modelData)
                                                ToolTip.visible: hovered
                                                ToolTip.text: "Delete this proxy set"
                                                contentItem: Text { text: "\u2715"; color: colorDisabled; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Item { Layout.fillWidth: true }
                            Text { text: pxTotalsText(); color: colorDisabled; font.pixelSize: 11 }
                        }
                    }

                    GridLayout {
                        columns: 2
                        rowSpacing: 10
                        columnSpacing: 15
                        Layout.fillWidth: true
                        enabled: proxyEnabledCheckBox.checked
                        opacity: enabled ? 1.0 : 0.5

                        // Compute device - which GPU/CPU generates the
                        // proxy, independent of the timeline's own preview
                        // decode device (Phase 4). Reuses the exact same
                        // backend tokens ("nvidia"/"vaapi"/"cpu") the
                        // render encoder picker already uses, rather than
                        // inventing a parallel device-identifier scheme -
                        // Backend.gpuDevices supplies real, detected
                        // hardware names/vendors for the labels.
                        Label { text: "Compute device:"; color: colorText; Layout.alignment: Qt.AlignRight }
                        ComboBox {
                            id: proxyComputeDeviceCombo
                            Layout.preferredWidth: 260
                            Layout.preferredHeight: 30
                            // deviceTokens[i] is the backend string actually
                            // passed to CacheManager::requestProxyGeneration()
                            // for model index i - "" (Auto) means prefer
                            // GPU, same fallback order as before Phase 4.
                            // Backend.gpuDevices' "id" is "nvidia-0"/
                            // "vaapi-0"/"cpu" - ONE entry per vendor, not per
                            // physical card (BackendManager::detectGPUDevices()
                            // hardcodes that; real per-device enumeration is
                            // Part D.3/D.4 of the plan and needs multi-GPU
                            // hardware to validate). On a two-identical-cards
                            // machine this list would therefore show a single
                            // entry for both - a known limitation, not a bug
                            // in this picker.
                            //
                            // Take the segment before the FIRST "-" rather
                            // than stripping a trailing "-<digits>": the plan's
                            // own future ids are "nvidia-<uuid>" and
                            // "vaapi-<renderNode>", neither of which ends in
                            // digits, so a trailing-digit strip would silently
                            // emit an unknown backend token the moment real
                            // enumeration lands (every device choice would
                            // then quietly degrade to Auto).
                            property var deviceTokens: [""].concat(Backend.gpuDevices.map(function(d) { return d.id.split("-")[0] }))
                            model: ["Auto (prefer GPU)"].concat(Backend.gpuDevices.map(function(d) { return d.name + " (" + d.vendor + ")" }))
                            contentItem: Text { text: parent.displayText; color: colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8 }
                            background: Rectangle { color: colorPanel; border.color: colorBorder; radius: 2 }
                        }

                        // Pause generation during playback
                        Label { text: ""; Layout.alignment: Qt.AlignRight }
                        CheckBox {
                            id: proxyPauseDuringPlaybackCheckBox
                            text: "Pause proxy generation during playback"
                            checked: false
                            contentItem: Text { text: parent.text; color: colorText; leftPadding: parent.indicator.width + 4 }
                        }

                        Label { text: ""; Layout.alignment: Qt.AlignRight }
                        ColumnLayout {
                            spacing: 2
                            CheckBox {
                                id: proxyGenerationPausedCheckBox
                                objectName: "proxyGenerationPausedCheckBox"
                                text: "Pause proxy generation"
                                checked: false
                                contentItem: Text { text: parent.text; color: colorText; leftPadding: parent.indicator.width + 4 }
                            }
                            Text {
                                Layout.leftMargin: 28
                                Layout.maximumWidth: 420
                                wrapMode: Text.WordWrap
                                color: colorDisabled
                                font.pixelSize: 11
                                text: "The proxy being generated finishes; the queued ones wait. Untick to continue with the queue."
                            }
                        }

                    }

                    Item { Layout.fillHeight: true }
                }
            }
            // --- CACHE TAB ---
            // Per-project (the .cache/ dir lives inside the project folder): the cache by
            // KIND with sub kinds (proxy sets, ...), sizes and an Empty button on each.
            // Data: Backend.cacheManager.cacheUsage (scanned off the GUI thread).
            Item {
                id: cacheTab
                objectName: "cacheTab"
                readonly property bool shown: projectSettingsWindow.visible && tabBar.currentIndex === 3
                property var expanded: ({ "proxies": true })
                readonly property var usage: Backend.cacheManager ? Backend.cacheManager.cacheUsage : []
                readonly property double totalBytes: {
                    var t = 0
                    for (var i = 0; i < usage.length; i++) t += usage[i].bytes
                    return t
                }
                onShownChanged: if (shown && Backend.cacheManager) Backend.cacheManager.refreshCacheUsage()

                function bytesText(b) {
                    if (!(b > 0)) return "0 B"
                    if (b < 1000) return Math.round(b) + " B"
                    if (b < 1e6) return (b / 1e3).toFixed(1) + " KB"
                    if (b < 1e9) return (b / 1e6).toFixed(1) + " MB"
                    return (b / 1e9).toFixed(1) + " GB"
                }
                function countText(n) {
                    var s = String(Math.round(n))
                    var out = ""
                    for (var i = 0; i < s.length; i++) {
                        if (i > 0 && (s.length - i) % 3 === 0) out += "\u2009"
                        out += s.charAt(i)
                    }
                    return out + (Math.round(n) === 1 ? " file" : " files")
                }
                function kindColor(kind) {
                    return kind === "proxies" ? "#3d8bff" : kind === "waveforms" ? "#3fb97a"
                         : kind === "thumbs" ? "#e0a030" : kind === "history" ? "#d65f8a"
                         : kind.indexOf("file:") === 0 ? "#7a7c7f" : "#9a7bd6"
                }
                function subLabel(kind, c) {
                    if (kind === "proxies" && c.res) {
                        var f = projectSettingsWindow.pxFormat(c.fmt)
                        return c.res + " \u00b7 " + (f ? f.label : c.fmt)
                    }
                    if (kind === "thumbs" && /^w\d+$/.test(c.key)) return c.key.slice(1) + " px wide"
                    if (kind === "history") return c.key === "saved" ? "Saved with the project" : c.key === "autosave" ? "Recovery copy" : c.label
                    return c.label
                }
                function subActive(kind, c) {
                    return kind === "proxies" && !!c.res && projectSettingsWindow.pxActiveKey === c.res + "@" + c.fmt
                }
                function ask(kind, key, title, bytes, active) {
                    confirmPopup.kind = kind
                    confirmPopup.key = key
                    confirmPopup.title = title
                    confirmPopup.bytes = bytes
                    confirmPopup.active = active
                    confirmPopup.open()
                }
                function doEmpty(kind, key) {
                    if (kind === "proxies") {
                        // proxy sets go through the main window: the active one first
                        // switches the preview back to the original media
                        var targets = []
                        for (var i = 0; i < usage.length; i++) {
                            if (usage[i].kind !== "proxies") continue
                            for (var j = 0; j < usage[i].children.length; j++) {
                                var c = usage[i].children[j]
                                if (c.res && (key === "" || key === c.key)) targets.push(c)
                            }
                        }
                        for (var k = 0; k < targets.length; k++)
                            projectSettingsWindow.proxyVariantEmptyRequested(targets[k].res, targets[k].fmt)
                        if (key !== "" && targets.length === 0) Backend.cacheManager.emptyCache(kind, key)
                        else if (key === "") Backend.cacheManager.emptyCache(kind, "")   // legacy loose files
                    } else {
                        // the whole history: also the steps of the open project, or the next save would write them again
                        if (kind === "history" && key === "" && projectSettingsWindow.timelineStore)
                            projectSettingsWindow.timelineStore.clearAllHistories()
                        Backend.cacheManager.emptyCache(kind, key)
                    }
                }
                Timer {
                    id: cacheDebounce
                    interval: 1000
                    onTriggered: if (cacheTab.shown) Backend.cacheManager.refreshCacheUsage()
                }
                Connections {
                    target: Backend.cacheManager
                    function onProxyStatsChanged() { if (cacheTab.shown) cacheDebounce.restart() }
                    function onProxyVariantDeleted(res, fmt) { if (cacheTab.shown) Backend.cacheManager.refreshCacheUsage() }
                }

                ScrollView {
                    anchors.fill: parent
                    contentWidth: availableWidth
                    clip: true
                    ColumnLayout {
                        width: parent.width - 12
                        spacing: 10

                        // ---- the whole cache: total on top, the kinds below ----
                        Rectangle {
                            objectName: "cacheCard"
                            Layout.fillWidth: true
                            implicitHeight: headerCol.implicitHeight + 28
                            radius: 8
                            color: colorPanel
                            border.color: colorBorder
                            border.width: 1
                            ColumnLayout {
                                id: headerCol
                                anchors.fill: parent
                                anchors.margins: 14
                                spacing: 8
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 10
                                    Label { text: "Project cache"; color: colorDisabled; font.pixelSize: 12 }
                                    Item { Layout.fillWidth: true }
                                    Label {
                                        text: Backend.cacheManager ? Backend.cacheManager.cacheDir : ""
                                        color: colorDisabled
                                        font.pixelSize: 11
                                        font.family: "Monospace"
                                        elide: Text.ElideMiddle
                                        Layout.maximumWidth: 340
                                    }
                                    Button {
                                        objectName: "cacheOpenFolder"
                                        text: "Open folder"
                                        enabled: Backend.cacheManager && Backend.cacheManager.cacheDir !== ""
                                        onClicked: Qt.openUrlExternally("file://" + Backend.cacheManager.cacheDir)
                                    }
                                    ToolButton {
                                        id: cacheRefreshButton
                                        objectName: "cacheRefresh"
                                        Accessible.name: "Refresh cache sizes"
                                        onClicked: Backend.cacheManager.refreshCacheUsage()
                                        contentItem: Text {
                                            text: "\u27f3"
                                            color: colorText
                                            font.pixelSize: 18
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                            RotationAnimator on rotation {
                                                running: Backend.cacheManager && Backend.cacheManager.cacheUsageBusy
                                                from: 0; to: 360; duration: 900; loops: Animation.Infinite
                                            }
                                        }
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    Label {
                                        objectName: "cacheTotal"
                                        Layout.alignment: Qt.AlignVCenter
                                        text: cacheTab.bytesText(cacheTab.totalBytes)
                                        color: colorText
                                        font.pixelSize: 30
                                        font.bold: true
                                    }
                                    Label {
                                        objectName: "cacheFree"
                                        Layout.fillWidth: true
                                        Layout.alignment: Qt.AlignVCenter
                                        horizontalAlignment: Text.AlignRight
                                        text: "Free on disk: " + (Backend.cacheManager && Backend.cacheManager.cacheFreeBytes > 0
                                                                   ? cacheTab.bytesText(Backend.cacheManager.cacheFreeBytes) : "\u2014")
                                        color: colorDisabled
                                        font.pixelSize: 12
                                    }
                                }
                                // stacked usage bar
                                Rectangle {
                                    Layout.fillWidth: true
                                    height: 8
                                    radius: 4
                                    color: "#3a3f47"
                                    clip: true
                                    Row {
                                        anchors.fill: parent
                                        Repeater {
                                            model: cacheTab.usage
                                            Rectangle {
                                                height: parent.height
                                                width: cacheTab.totalBytes > 0 ? parent.width * modelData.bytes / cacheTab.totalBytes : 0
                                                color: cacheTab.kindColor(modelData.kind)
                                            }
                                        }
                                    }
                                }
                                // legend
                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 16
                                    Repeater {
                                        model: cacheTab.usage
                                        Row {
                                            spacing: 5
                                            Rectangle { width: 8; height: 8; radius: 4; color: cacheTab.kindColor(modelData.kind); anchors.verticalCenter: parent.verticalCenter }
                                            Label { text: modelData.label + "  " + cacheTab.bytesText(modelData.bytes); color: colorDisabled; font.pixelSize: 11 }
                                        }
                                    }
                                }
                                // ---- the kinds: parts of the total above, so inside its card ----
                                Repeater {
                                    model: cacheTab.usage
                                    Rectangle {
                                        id: kindCard
                                        required property var modelData
                                        readonly property string kind: modelData.kind
                                        readonly property var kids: modelData.children
                                        readonly property bool open: kids.length > 0 && cacheTab.expanded[kind] === true
                                        objectName: "cacheKind_" + kind
                                        Layout.fillWidth: true
                                        implicitHeight: kindCol.implicitHeight + 20
                                        radius: 6
                                        color: colorBackground
                                        border.color: colorBorder
                                        border.width: 1
                                        property double bytes: modelData.bytes
                                        property double files: modelData.files

                                        ColumnLayout {
                                            id: kindCol
                                            anchors.fill: parent
                                            anchors.margins: 10
                                            spacing: 6
                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: 8
                                                Rectangle { width: 10; height: 10; radius: 5; color: cacheTab.kindColor(kindCard.kind) }
                                                Label {
                                                    text: kindCard.kids.length > 0 ? (kindCard.open ? "\u25be" : "\u25b8") : ""
                                                    color: colorDisabled
                                                    Layout.preferredWidth: 12
                                                }
                                                Label {
                                                    text: modelData.label
                                                    color: colorText
                                                    font.pixelSize: 14
                                                    font.bold: true
                                                }
                                                Loader {   // destroyed when idle, see LoadingDialog.qml
                                                    active: modelData.busy
                                                    visible: active
                                                    sourceComponent: BusyIndicator { implicitWidth: 16; implicitHeight: 16 }
                                                }
                                                Label { visible: modelData.busy; text: "generating\u2026"; color: colorDisabled; font.pixelSize: 11 }
                                                Item { Layout.fillWidth: true }
                                                Label { text: cacheTab.countText(modelData.files); color: colorDisabled; font.pixelSize: 11 }
                                                Label {
                                                    text: cacheTab.bytesText(modelData.bytes)
                                                    color: colorText
                                                    font.pixelSize: 14
                                                    Layout.preferredWidth: 80
                                                    horizontalAlignment: Text.AlignRight
                                                }
                                                Button {
                                                    objectName: "cacheKindEmpty_" + kindCard.kind
                                                    visible: modelData.deletable
                                                    text: "\ud83d\uddd1 Empty"
                                                    enabled: modelData.bytes > 0 || modelData.files > 0
                                                    Accessible.name: "Empty " + modelData.label
                                                    onClicked: {
                                                        var act = false
                                                        for (var i = 0; i < kindCard.kids.length; i++) if (cacheTab.subActive(kindCard.kind, kindCard.kids[i])) act = true
                                                        cacheTab.ask(kindCard.kind, "", modelData.label, modelData.bytes, act)
                                                    }
                                                    contentItem: Text {
                                                        text: parent.text
                                                        color: parent.enabled ? (parent.hovered ? "#ff7b72" : colorText) : colorDisabled
                                                        horizontalAlignment: Text.AlignHCenter
                                                        verticalAlignment: Text.AlignVCenter
                                                    }
                                                    background: Rectangle {
                                                        radius: 4
                                                        color: parent.hovered && parent.enabled ? "#3d2528" : "transparent"
                                                        border.color: parent.hovered && parent.enabled ? "#ff7b72" : colorBorder
                                                    }
                                                }
                                            }
                                            // share bar
                                            Rectangle {
                                                Layout.fillWidth: true
                                                height: 3
                                                radius: 1.5
                                                color: "#3a3f47"
                                                Rectangle {
                                                    height: parent.height
                                                    radius: 1.5
                                                    width: cacheTab.totalBytes > 0 ? parent.width * modelData.bytes / cacheTab.totalBytes : 0
                                                    color: cacheTab.kindColor(kindCard.kind)
                                                }
                                            }
                                            // sub rows
                                            Repeater {
                                                model: kindCard.open ? kindCard.kids : []
                                                RowLayout {
                                                    id: subRow
                                                    required property var modelData
                                                    objectName: "cacheSub_" + kindCard.kind + "_" + modelData.key
                                                    Layout.fillWidth: true
                                                    Layout.leftMargin: 24
                                                    spacing: 8
                                                    Label {
                                                        text: cacheTab.subLabel(kindCard.kind, modelData)
                                                        color: colorText
                                                        font.pixelSize: 12
                                                    }
                                                    Label {
                                                        text: modelData.detail
                                                        visible: text !== ""
                                                        color: colorDisabled
                                                        font.pixelSize: 11
                                                    }
                                                    Label {
                                                        visible: cacheTab.subActive(kindCard.kind, modelData)
                                                        text: "active"
                                                        color: colorHighlight
                                                        font.pixelSize: 11
                                                    }
                                                    Loader {   // destroyed when idle, see LoadingDialog.qml
                                                        active: !!modelData.busy
                                                        visible: active
                                                        sourceComponent: BusyIndicator { implicitWidth: 14; implicitHeight: 14 }
                                                    }
                                                    Item { Layout.fillWidth: true }
                                                    Label { text: cacheTab.countText(modelData.files); color: colorDisabled; font.pixelSize: 11 }
                                                    Label {
                                                        text: cacheTab.bytesText(modelData.bytes)
                                                        color: colorText
                                                        font.pixelSize: 12
                                                        Layout.preferredWidth: 80
                                                        horizontalAlignment: Text.AlignRight
                                                    }
                                                    Button {
                                                        objectName: "cacheSubEmpty_" + kindCard.kind + "_" + subRow.modelData.key
                                                        text: "\ud83d\uddd1 Empty"
                                                        enabled: subRow.modelData.bytes > 0 || subRow.modelData.files > 0
                                                        Accessible.name: "Empty " + cacheTab.subLabel(kindCard.kind, subRow.modelData)
                                                        onClicked: cacheTab.ask(kindCard.kind, subRow.modelData.key,
                                                                                kindCard.modelData.label + " \u00b7 " + cacheTab.subLabel(kindCard.kind, subRow.modelData),
                                                                                subRow.modelData.bytes, cacheTab.subActive(kindCard.kind, subRow.modelData))
                                                        contentItem: Text {
                                                            text: parent.text
                                                            color: parent.enabled ? (parent.hovered ? "#ff7b72" : colorText) : colorDisabled
                                                            font.pixelSize: 11
                                                            horizontalAlignment: Text.AlignHCenter
                                                            verticalAlignment: Text.AlignVCenter
                                                        }
                                                        background: Rectangle {
                                                            radius: 4
                                                            color: parent.hovered && parent.enabled ? "#3d2528" : "transparent"
                                                            border.color: parent.hovered && parent.enabled ? "#ff7b72" : colorBorder
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                        // click on the card header toggles the sub rows
                                        MouseArea {
                                            objectName: "cacheToggle_" + kindCard.kind
                                            x: 0; y: 0
                                            width: kindCard.width - 190
                                            height: 36
                                            enabled: kindCard.kids.length > 0
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: {
                                                var e = Object.assign({}, cacheTab.expanded)
                                                e[kindCard.kind] = !(e[kindCard.kind] === true)
                                                cacheTab.expanded = e
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            visible: cacheTab.usage.length === 0
                            text: "No cache folder yet (it is created next to the project file)."
                            color: colorDisabled
                            font.pixelSize: 12
                        }
                        Item { Layout.preferredHeight: 6 }
                    }
                }

                Popup {
                    id: confirmPopup
                    objectName: "cacheConfirm"
                    modal: true
                    anchors.centerIn: parent
                    width: 440
                    padding: 16
                    closePolicy: Popup.CloseOnEscape
                    property string kind: ""
                    property string key: ""
                    property string title: ""
                    property double bytes: 0
                    property bool active: false
                    background: Rectangle { color: colorBackground; radius: 8; border.color: colorBorder }
                    contentItem: ColumnLayout {
                        spacing: 14
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: colorText
                            text: "Empty " + confirmPopup.title + " (" + cacheTab.bytesText(confirmPopup.bytes) + ")? The files are deleted; "
                                  + (confirmPopup.kind === "waveforms" ? "the waveforms are generated again in the background."
                                     : confirmPopup.kind === "history"
                                       ? (confirmPopup.key === "" ? "nothing done so far can be undone any more, on any timeline."
                                                                  : "the steps of the open project stay until you close it.")
                                     : "they can be generated again.")
                                  + (confirmPopup.active ? " Playback switches to the original media." : "")
                        }
                        RowLayout {
                            Layout.alignment: Qt.AlignRight
                            spacing: 10
                            Button { text: "Cancel"; objectName: "cacheConfirmCancel"; onClicked: confirmPopup.close() }
                            Button {
                                text: "Empty"
                                objectName: "cacheConfirmOk"
                                highlighted: true
                                onClicked: {
                                    confirmPopup.close()
                                    cacheTab.doEmpty(confirmPopup.kind, confirmPopup.key)
                                }
                            }
                        }
                    }
                }
            }
            // --- HISTORY TAB ---
            // Every timeline's operations with a date range and a text filter.
            // Restoring a version is in Edit > History...
            Item {
                id: historyTab
                objectName: "historyTab"
                readonly property bool shown: projectSettingsWindow.visible && tabBar.currentIndex === 4
                property var allRows: []
                onShownChanged: if (shown) reload()
                function reload() {
                    allRows = (!isNewProject && projectSettingsWindow.timelineStore) ? projectSettingsWindow.timelineStore.allHistoryRows() : []
                }
                readonly property bool filtered: historyFrom.text !== "" || historyTo.text !== "" || historySearch.text !== ""
                readonly property var rows: {
                    var from = historyFrom.value, to = historyTo.value
                    var words = historySearch.text.trim().toLowerCase().split(/\s+/).filter(function(w) { return w !== "" })
                    return allRows.filter(function(r) {
                        var day = Qt.formatDate(new Date(r.ts), "yyyy-MM-dd")
                        if ((from !== "" && day < from) || (to !== "" && day > to)) return false
                        var t = (r.label + " " + r.timeline + " " + r.clientName).toLowerCase()
                        return words.every(function(w) { return t.indexOf(w) >= 0 })
                    })
                }

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Label { text: "From"; color: colorDisabled; font.pixelSize: 12 }
                        DateField { id: historyFrom; objectName: "historyFrom"; placeholder: "YYYY-MM-DD" }
                        Label { text: "to"; color: colorDisabled; font.pixelSize: 12 }
                        DateField { id: historyTo; objectName: "historyTo"; placeholder: "YYYY-MM-DD" }
                        TextField {
                            id: historySearch
                            objectName: "historySearch"
                            Layout.fillWidth: true
                            placeholderText: "Search operation or timeline"
                            color: colorText
                            selectByMouse: true
                            font.pixelSize: 12
                        }
                        Button {
                            text: "Clear"
                            enabled: historyTab.filtered
                            onClicked: { historyFrom.text = ""; historyTo.text = ""; historySearch.text = "" }
                        }
                    }
                    HistoryList {
                        objectName: "historyTabList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        showTimeline: true
                        rows: historyTab.rows
                        emptyText: historyTab.allRows.length > 0 ? "No operation matches the filter." : "No operations yet."
                    }
                    Label {
                        objectName: "historyCount"
                        color: colorDisabled
                        font.pixelSize: 11
                        text: historyTab.filtered ? historyTab.rows.length + " of " + historyTab.allRows.length + " operations"
                                                  : historyTab.allRows.length + (historyTab.allRows.length === 1 ? " operation" : " operations")
                    }
                }
            }
        }

        // 3. LÁBLÉC (GOMBOK)
        RowLayout {
            Layout.alignment: Qt.AlignRight
            spacing: 10

            Button {
                id: cancelButton
                text: "Cancel"
                Accessible.name: "Cancel project settings"
                onClicked: projectSettingsWindow.requestClose()
                background: Rectangle {
                    color: "transparent"
                    border.color: colorBorder
                    radius: 2
                }
                contentItem: Text { text: parent.text; color: colorText; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
            }

            Button {
                id: okButton
                text: "✓ OK"
                highlighted: true
                Accessible.name: "Confirm project settings"
                // Catches the conflict case before the user can even
                // click - the inline red error in the click handler
                // below is still there as a fallback (e.g. the conflict
                // appearing between opening the dialog and clicking).
                enabled: fileNameField.text.trim() !== ""
                         && projectLocationField.text.trim() !== ""
                         && projectNameField.text.trim() !== ""
                         && !(projectSettingsWindow.isNewProject
                              && Backend.projectFolderWouldConflict(
                                     projectLocationField.text, projectNameField.text))
                opacity: enabled ? 1.0 : 0.5
                onClicked: {
                    // Validate required fields
                    if (fileNameField.text.trim() === "") {
                        console.log("Error: File name is required")
                        return
                    }
                    if (projectLocationField.text.trim() === "") {
                        console.log("Error: Location is required")
                        return
                    }
                    if (projectNameField.text.trim() === "") {
                        console.log("Error: Project name is required")
                        return
                    }

                    // For a NEW project, create its own dedicated folder
                    // now and treat THAT as project/location from here
                    // on: the user's "Location" is only the parent. Done
                    // before accepted() is emitted, because main.qml's
                    // onAccepted already clears the project bin and
                    // resets the timeline - a failure after that point
                    // would leave a half-created project with nowhere to
                    // save. For isNewProject === false (Project
                    // Settings of an already-open project) the location
                    // is used verbatim and no folder is created/moved.
                    var effectiveLocation = projectLocationField.text.trim()
                    if (projectSettingsWindow.isNewProject) {
                        if (Backend.projectFolderWouldConflict(effectiveLocation, projectNameField.text)) {
                            folderErrorLabel.text =
                                "\"" + Backend.resolveProjectFolderPath(effectiveLocation, projectNameField.text) +
                                "\" already exists. Choose a different project name or location."
                            return
                        }
                        var createdFolder = Backend.createProjectFolder(
                            effectiveLocation, projectNameField.text)
                        if (createdFolder === "") {
                            folderErrorLabel.text =
                                "Could not create the project folder in \"" +
                                effectiveLocation +
                                "\". Check that the location exists and is writable."
                            return
                        }
                        effectiveLocation = createdFolder
                        projectLocationField.text = createdFolder
                        folderErrorLabel.text = ""
                    }

                    projectSettingsWindow.commitSettings(effectiveLocation)
                }
                background: Rectangle {
                    color: parent.down ? "#2a9ad0" : colorHighlight
                    radius: 2
                }
                contentItem: Text { text: parent.text; color: "white"; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
            }
        }
    }

    // Asks before a proxy set is deleted: its cache files go with it. Not closable
    // by a stray click - only Delete / Cancel / Esc.
    Dialog {
        id: pxRemoveDialog
        objectName: "pxRemoveDialog"
        title: "Delete Proxy Set"
        width: 470
        modal: true
        anchors.centerIn: parent
        closePolicy: Popup.CloseOnEscape
        property var row: null
        function ask(r) { row = r; open() }
        Label {
            width: pxRemoveDialog.availableWidth
            wrapMode: Text.WordWrap
            text: pxRemoveDialog.row
                  ? ("Delete the " + pxRemoveDialog.row.res + " \u00b7 " + pxRemoveDialog.row.label + " proxy set?"
                     + (pxRemoveDialog.row.ready > 0
                        ? (" Its " + pxRemoveDialog.row.ready + " proxy file(s)" + (pxRemoveDialog.row.disk ? " (" + pxRemoveDialog.row.disk + ")" : "")
                           + " are deleted from the cache.")
                        : "")
                     + (pxRemoveDialog.row.queued + pxRemoveDialog.row.generating > 0 ? " Its queued proxies are cancelled." : "")
                     + (pxRemoveDialog.row.active ? " It is the active proxy: the preview switches to the original media." : ""))
                  : ""
        }
        footer: DialogButtonBox {
            Button { text: "Delete"; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: "Cancel"; DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: if (row) pxRemove(row.key)
    }

    // A changed size or rate of a timeline that is inside another one, or has
    // one inside: all of them change, or none. Also the message when a change
    // or a delete is not possible (tell()).
    Dialog {
        id: connectedDialog
        objectName: "connectedDialog"
        width: 500
        modal: true
        anchors.centerIn: parent
        closePolicy: Popup.CloseOnEscape
        property var change: null           // tlConnectedChange(), null = only a message
        property string message: ""
        property string effectiveLocation: ""
        function tell(t, m) { title = t; message = m; change = null; open() }
        function ask(c, loc) {
            title = "Connected Timelines"
            change = c
            effectiveLocation = loc
            message = "\"" + c.name + "\" is connected to: " + c.names.map(function(n) { return "\"" + n + "\"" }).join(", ")
                      + " (one is inside the other). They must have the same size and frame rate, so ALL of them change to "
                      + c.text + "."
            open()
        }
        Label {
            objectName: "connectedText"
            width: connectedDialog.availableWidth
            wrapMode: Text.WordWrap
            text: connectedDialog.message
        }
        footer: DialogButtonBox {
            Button { text: connectedDialog.change ? "Change All" : "OK"; highlighted: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: "Cancel"; visible: !!connectedDialog.change; DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: {
            var c = change
            if (!c) return
            var src = tlModel.get(c.from)
            for (var i = 0; i < tlModel.count; i++) {
                if (c.others.indexOf(tlModel.get(i).id) < 0) continue
                var keys = ["pw", "ph", "pfps", "pname"]
                for (var k = 0; k < keys.length; k++) tlModel.setProperty(i, keys[k], src[keys[k]])
                tlRefreshInfo(i)
            }
            tlTied = tlTied.concat(c.keys)
            tlSelect(tlSelected)
            var loc = effectiveLocation
            Qt.callLater(function() { projectSettingsWindow.commitSettings(loc) })
        }
        onRejected: tlTied = []
    }

    Dialog {
        id: rescaleDialog
        title: "Frame Size Changes"
        modal: true
        anchors.centerIn: parent
        closePolicy: Popup.NoAutoClose

        // {key, name, live, oldW, oldH, newW, newH} (tlRescaleCandidates())
        property var sizeChange: null
        property string effectiveLocation: ""

        Label {
            id: rescaleText
            width: 460
            wrapMode: Text.WordWrap
            text: rescaleDialog.sizeChange
                  ? ((tlTied.indexOf(rescaleDialog.sizeChange.key) >= 0
                      ? "The frame size of the connected timelines changes from "
                      : rescaleDialog.sizeChange.live
                      ? "The project frame size changes from "
                      : "The frame size of the timeline \"" + rescaleDialog.sizeChange.name + "\" changes from ")
                     + rescaleDialog.sizeChange.oldW + "x" + rescaleDialog.sizeChange.oldH
                     + " to " + rescaleDialog.sizeChange.newW + "x" + rescaleDialog.sizeChange.newH
                     + ". Rescale the existing clip transforms (position, size, keyframes) to the new frame?")
                  : ""
        }

        footer: DialogButtonBox {
            Button { text: "Rescale"; highlighted: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: "Keep as is"; DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole }
            Button { text: "Cancel"; DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }

        function decide(d) {
            var m = projectSettingsWindow.rescaleDecisions
            m[sizeChange.key] = d
            if (tlTied.indexOf(sizeChange.key) >= 0)
                for (var i = 0; i < tlTied.length; i++) m[tlTied[i]] = d
            projectSettingsWindow.rescaleDecisions = m
            var loc = effectiveLocation
            close()
            // the next timeline's question (if any) opens after this one closed
            Qt.callLater(function() { projectSettingsWindow.commitSettings(loc) })
        }
        onAccepted: decide("rescale")
        onDiscarded: decide("keep")
        // Cancel: leave everything (profile included) as it was; the settings dialog stays open.
        onRejected: { projectSettingsWindow.rescaleDecisions = ({}); tlTied = [] }
    }

    // Split out of the OK button's onClicked so the Part J.3 conflict
    // dialog above can delay it (or the open-time backfill prompt's
    // "Generate Now"/"Later" could, if ever threaded through here -
    // currently that one only touches already-open-project settings
    // directly via Backend, not this dialog). effectiveLocation is
    // threaded through explicitly rather than re-read from
    // projectLocationField.text, since for a brand-new project that
    // field was just rewritten to the freshly-created folder path above.
    function commitSettings(effectiveLocation) {
        // Frame-size change on an open project with transformed clips: ask
        // first (Cancel = nothing is changed at all and the dialog stays).
        // Every timeline whose frame size changes is asked, one after the
        // other (the live one's answer is applied by main.qml, the others'
        // on their stored clips by TimelineStore.applyDialogPlan()).
        rescaleRequest = null
        var connected = tlConnectedChange()
        if (connected) {
            if (connected.problem !== "") connectedDialog.tell("Connected Timelines", connected.problem)
            else connectedDialog.ask(connected, effectiveLocation)
            return
        }
        var cands = tlRescaleCandidates()
        var rescaleFor = ({})
        for (var ci = 0; ci < cands.length; ci++) {
            var cd = cands[ci]
            var dec = rescaleDecisions[cd.key]
            if (dec === undefined) {
                rescaleDialog.sizeChange = cd
                rescaleDialog.effectiveLocation = effectiveLocation
                rescaleDialog.open()
                return
            }
            if (dec !== "rescale") continue
            var rq = { oldW: cd.oldW, oldH: cd.oldH, newW: cd.newW, newH: cd.newH }
            if (cd.live) rescaleRequest = rq
            else rescaleFor[cd.key] = rq
        }
        rescaleDecisions = ({})
        tlTied = []
        // The timeline rows for the store (open project only; a new project
        // gets its one timeline from main.qml's new-project path).
        timelinesPlan = (!isNewProject && timelineStore) ? tlBuildPlan(rescaleFor) : null

        // D15/J.3.5: unchecking "Enable proxy editing" entirely cancels
        // whatever's still queued UNCONDITIONALLY, no prompt - the user
        // already said "stop", asking "are you sure you want to stop"
        // would be absurd. Read before the setSetting() below overwrites
        // it. Does NOT touch an in-flight job for the same reason the
        // Part J.3 conflict dialog doesn't: only the generator itself
        // knows when it has actually stopped.
        var wasProxyEnabled = String(Backend.getSetting("project/proxyEnabled", false)) === "true"
        if (wasProxyEnabled && !proxyEnabledCheckBox.checked) {
            Backend.cacheManager.cancelPendingProxyGeneration("proxy-disabled")
        }

        // A brand-new project starts with every render quality/speed
        // family at its default (project/* is process-wide state that
        // would otherwise carry over from the previously open project).
        if (isNewProject) {
            var rqFamilies = ["nvenc", "vaapi", "x26x", "vp9"]
            for (var rqi = 0; rqi < rqFamilies.length; rqi++)
                Backend.setSetting("project/renderQuality/" + rqFamilies[rqi], "")
        }

        // Save project info
        Backend.setSetting("project/fileName", fileNameField.text)
        Backend.setSetting("project/location", effectiveLocation)
        Backend.setSetting("project/name", projectNameField.text)
        Backend.setSetting("project/description", projectDescriptionField.text)

        // The live profile + clip fitting are the ACTIVE timeline row's
        // (Timelines tab). A row keeps its numbers verbatim unless a profile
        // was picked for it, so an untouched OK changes nothing.
        profileChanged = false
        var actRow = tlModel.count > 0 ? tlModel.get(tlActiveRow()) : null
        if (actRow) {
            var ast = tlSettingsOf(actRow)
            profileChanged = String(Backend.getSetting("project/width", "auto")) !== String(ast.width)
                || String(Backend.getSetting("project/height", "auto")) !== String(ast.height)
                || String(Backend.getSetting("project/fps", "auto")) !== String(ast.fps)
            Backend.setSetting("project/width", ast.width)
            Backend.setSetting("project/height", ast.height)
            Backend.setSetting("project/fps", ast.fps)
            // Clip fitting (only affects clips added from now on)
            Backend.setSetting("project/fitScaling", ast.fit.scaling)
            Backend.setSetting("project/fitAnchorH", ast.fit.anchorH)
            Backend.setSetting("project/fitAnchorV", ast.fit.anchorV)
        }

        // Canvas frame is an app-wide view preference, not part of the project JSON.
        Backend.setSetting("monitor/showCanvasFrame", canvasFrameCheckBox.checked)

        // Save decoder setting
        var decoderIds = ["nvdec_h264", "vaapi_h264", "avdec_h264"]
        if (!decoderTouched && decoderOriginal !== "") {
            Backend.setSetting("project/decoder", decoderOriginal) // untouched: keep the stored value as is
        } else {
            Backend.setSetting("project/decoder", decoderIds[timelinePreviewCombo.currentIndex])
        }

        // Track counts of the active timeline (informational; the real tracks
        // are each timeline's state.tracks)
        if (actRow) {
            Backend.setSetting("project/videoTracks", actRow.vTracks)
            Backend.setSetting("project/audioTracks", actRow.aTracks)
        }

        // Save thumbnail settings
        Backend.setSetting("project/videoThumbnails", videoThumbnailsCheckBox.checked)
        Backend.setSetting("project/audioThumbnails", audioThumbnailsCheckBox.checked)

        // Save proxy settings. The variant list and the active proxy are not written
        // here for an existing project (Add / delete act at once, the top bar switches
        // the active one); a new project gets its list now.
        var oldProxyEnabled = String(Backend.getSetting("project/proxyEnabled", false)) === "true"
        Backend.setSetting("project/proxyEnabled", proxyEnabledCheckBox.checked)
        if (isNewProject) {
            Backend.setProxyVariantsForNewProject(pxNewList)   // stored once the project's cache exists
            Backend.setProxyActiveVariant("")
        }
        Backend.setSetting("project/proxyPauseDuringPlayback", proxyPauseDuringPlaybackCheckBox.checked)
        Backend.cacheManager.setProxyPauseDuringPlayback(proxyPauseDuringPlaybackCheckBox.checked)
        Backend.setSetting("project/proxyGenerationPaused", proxyGenerationPausedCheckBox.checked)
        Backend.cacheManager.setProxyQueuePaused(proxyGenerationPausedCheckBox.checked)
        Backend.setSetting("project/proxyComputeDevice", proxyComputeDeviceCombo.deviceTokens[proxyComputeDeviceCombo.currentIndex])

        // proxyEnabled just (possibly) changed: setSetting() has no change
        // notification BackendManager could react to, so ask it to re-derive
        // which proxies should be installed.
        var newProxyEnabled = String(Backend.getSetting("project/proxyEnabled", false)) === "true"
        if (oldProxyEnabled !== newProxyEnabled && !isNewProject && Backend.proxyActiveVariant() !== "") {
            projectSettingsWindow.proxySwitchRequested(newProxyEnabled
                ? "Switching proxy to " + Backend.getSetting("project/proxyActiveResolution", "") + "…"
                : "Switching to original media…")
        } else {
            Backend.refreshProxyInstallations()
        }

        guardBypass = true
        projectSettingsWindow.accepted()
        projectSettingsWindow.close()
    }

    // "Close without saving?" - Cancel / X / Esc with unsaved changes
    Dialog {
        id: unsavedDialog
        objectName: "unsavedDialog"
        title: "Unsaved changes"
        width: 420
        modal: true
        anchors.centerIn: parent
        closePolicy: Popup.CloseOnEscape      // Esc = Keep editing
        padding: 16
        function ask() {
            var areas = projectSettingsWindow.changedAreas()
            unsavedAreas = areas.length > 0 ? ("Changed: " + areas.join(", ")) : ""
            open()
        }
        function discard() { close(); projectSettingsWindow.discardAndClose() }
        property string unsavedAreas: ""
        contentItem: Label {
            id: unsavedText
            wrapMode: Text.WordWrap
            text: "You changed settings that are not saved yet. Close without saving?"
                  + (unsavedDialog.unsavedAreas !== "" ? "\n\n" + unsavedDialog.unsavedAreas : "")
        }
        // own footer row: the buttons keep a margin to the dialog's edges
        footer: Item {
            implicitHeight: unsavedButtons.implicitHeight + 28
            RowLayout {
                id: unsavedButtons
                anchors.right: parent.right
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                spacing: 10
                Button { objectName: "unsavedDiscard"; text: "Discard changes"; onClicked: unsavedDialog.discard() }
                Button { objectName: "unsavedKeep"; text: "Keep editing"; highlighted: true; focus: true; onClicked: unsavedDialog.close() }
            }
        }
    }
}
