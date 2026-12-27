import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0
import "components"

// Application-wide preferences (File > Settings...).
//
// Deliberately separate from ProjectSettingsDialog.qml, which edits the
// CURRENT PROJECT's profile (resolution/fps/location) AND its per-project
// Cache usage (the cache lives inside the project folder, so a GLOBAL
// cache browser here would have no project to act on - moved there on
// user's explicit call after reconsidering the original plan).
//
// Deliberately does NOT duplicate decoder/encoder selection - the
// decoder is already reachable from the toolbar combo box in main.qml,
// and encoder choice is a per-export setting in the Render workspace
// (RenderSettings.qml's own "Encoder Device" combo), not a global
// preference that belongs here.
//
// Sidebar (vertical) tabs, not a horizontal TabBar like
// ProjectSettingsDialog - user's explicit choice, anticipating more
// sections being added here over time than the 2 there are today.
Window {
    id: settingsWindow
    title: "Settings — GPU Cine Studio"
    width: 780
    // Tall enough for the AI page's copy boxes; never taller than the screen.
    height: Math.min(720, Screen.desktopAvailableHeight - 60)
    minimumWidth: 520
    minimumHeight: 360
    visible: false

    modality: Qt.ApplicationModal
    flags: Qt.Dialog | Qt.WindowStaysOnTopHint

    readonly property color colorBackground: "#31363b"
    readonly property color colorPanel: "#232629"
    readonly property color colorText: "#eff0f1"
    readonly property color colorSubText: "#a0a4a8"
    readonly property color colorHighlight: "#3daee9"
    readonly property color colorBorder: "#5d6066"
    color: colorBackground

    Component.onCompleted: {
        x = (Screen.width - width) / 2
        y = (Screen.height - height) / 2
    }

    // The log file's size is read from disk, so it has to be re-read
    // every time the dialog is opened (and after a clear) - there is no
    // change notification for a plain file.
    property string logSizeText: "-"

    // Emitted when the Autosave settings change, so main.qml can refresh
    // root.autosaveEnabled / root.autosaveIntervalSec immediately.
    signal autosaveSettingsChanged()
    signal reportProblem()

    // Opens the dialog on the Codecs page.
    function showCodecsPage() {
        sidebar.currentIndex = 6
        show()
        raise()
    }

    // Opens the dialog on AI > Assistant.
    function showAiPage() {
        sidebar.currentIndex = 7
        show()
        raise()
    }

    // Opens the dialog on AI > Models; what: a model's id or a task to go to.
    function showAiModelsPage(task) {
        sidebar.currentIndex = 9
        show()
        raise()
        if (task) aiModelsPage.show(task)
    }

    // An AI asks for a model to be downloaded / deleted: the user answers here.
    function modelQuestion() { return aiModelsPage.questionText }
    function askAboutModel(id, action) {
        if (aiModelsPage.asking) return false
        showAiModelsPage(id)
        aiModelsPage.question(id, action)
        return true
    }

    // Test/automation helper: the item with this objectName anywhere below
    // the AI page (walks children and Flickable content items).
    function findAiItem(name, node) {
        node = node || aiPageRoot
        if (node.objectName === name) return node
        var kids = []
        if (node.children) for (var i = 0; i < node.children.length; i++) kids.push(node.children[i])
        if (node.contentItem && node.contentItem !== node) kids.push(node.contentItem)
        for (var j = 0; j < kids.length; j++) {
            var r = findAiItem(name, kids[j])
            if (r) return r
        }
        return null
    }

    // Scrolls the AI page so the named item is fully visible (automation).
    function revealAiItem(name) {
        var it = findAiItem(name)
        if (!it) return false
        var f = aiScroll.contentItem
        var y = it.mapToItem(aiCol, 0, 0).y
        if (y < f.contentY) f.contentY = Math.max(0, y - 8)
        else if (y + it.height > f.contentY + f.height)
            f.contentY = Math.min(f.contentHeight - f.height, y + it.height - f.height + 8)
        return true
    }

    function refreshLogInfo() {
        logSizeText = Backend.operationLogSize()
    }
    // Machine-wide defaults for new projects (proxy_build_plan.md F.1) -
    // same id list as ProjectSettingsDialog.qml's proxyFormats, kept in
    // sync by hand since this dialog doesn't need the GB/hour helper text.
    readonly property var proxyFormatIds: ["h264_intra", "h264_longgop", "h265_intra", "raw_i420", "dnxhr_lb"]
    // No "(NVENC)" in the H.26x labels any more: which encoder actually runs
    // is the Compute device setting's business now, not the format's. The
    // three fixed-encoder formats say so, since the device picker below has
    // no effect on them (ProxyGenerator hardcodes avenc_dnxhd /
    // no encoder at all) - mirrors ProjectSettingsDialog's helper text.
    readonly property var proxyFormatLabels: [
        "H.264 all-intra", "H.264 long-GOP", "H.265 all-intra (estimated)",
        "Raw I420 (uncompressed, no encoder)", "DNxHR LB (fixed CPU encoder)"
    ]
    function loadProxyDefaults() {
        proxyDefaultEnabledCheck.checked = Backend.getSetting("proxy/defaultEnabled", false)
        var resPreset = Backend.getSetting("proxy/defaultTargetResolution", "960x540")
        var resIdx = proxyDefaultResolutionCombo.model.indexOf(resPreset)
        proxyDefaultResolutionCombo.currentIndex = resIdx >= 0 ? resIdx : 2 // 960x540
        var fmtId = Backend.getSetting("proxy/defaultFormat", "h264_intra")
        var fmtIdx = proxyFormatIds.indexOf(fmtId)
        proxyDefaultFormatCombo.currentIndex = fmtIdx >= 0 ? fmtIdx : 0
        proxyDefaultPauseCheck.checked = Backend.getSetting("proxy/defaultPauseDuringPlayback", false)
        var devToken = Backend.getSetting("proxy/defaultComputeDevice", "")
        var devIdx = proxyDefaultDeviceCombo.deviceTokens.indexOf(devToken)
        proxyDefaultDeviceCombo.currentIndex = devIdx >= 0 ? devIdx : 0
    }
    onVisibleChanged: {
        if (visible) { refreshLogInfo(); loadProxyDefaults() }
        else keyboardPage.resetUiState()
    }

    // Esc = the Close button, innermost first: an open combo list and the
    // key capture cell get the key themselves (this shortcut is off then),
    // an inline question is cancelled before the window closes.
    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: settingsWindow.visible && keyboardPage.captureId === ""
                 && !settingsWindow.comboPopupOpen
        onActivated: settingsWindow.escPressed()
    }
    readonly property bool comboPopupOpen:
        proxyDefaultResolutionCombo.popup.visible || proxyDefaultFormatCombo.popup.visible
        || proxyDefaultDeviceCombo.popup.visible || thumbDeviceCombo.popup.visible
    function escPressed() {
        if (keyboardPage.pendingId !== "") { keyboardPage.pendingId = ""; return }
        if (keyboardPage.confirmResetAll) { keyboardPage.confirmResetAll = false; return }
        // as a mouse click on Close: the focus leaves a text field / spin box
        // first, so a typed value is committed the same way
        closeButton.forceActiveFocus()
        closeButton.clicked()
    }

    component SidebarButton: Button {
        id: sidebarButton
        property bool current: false
        Layout.fillWidth: true
        Layout.preferredHeight: 34
        flat: true
        contentItem: Text {
            text: sidebarButton.text
            color: sidebarButton.current ? settingsWindow.colorText : settingsWindow.colorSubText
            font.pixelSize: 13
            font.bold: sidebarButton.current
            leftPadding: 12
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            color: sidebarButton.current ? settingsWindow.colorPanel : "transparent"
            radius: 3
            Rectangle {
                width: 3
                height: parent.height
                color: settingsWindow.colorHighlight
                visible: sidebarButton.current
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 14

        Label {
            text: "Settings"
            color: settingsWindow.colorText
            font.pixelSize: 18
            font.bold: true
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            // ---------------- Sidebar ----------------
            // Fixed pixel width throughout (not Layout.preferredWidth) -
            // deliberately NOT relying on RowLayout/ColumnLayout fill
            // apportionment for the sidebar's own width, after that
            // produced a layout bug where the sidebar claimed almost the
            // entire window instead of staying at 140px.
            Column {
                id: sidebar
                width: 140
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                spacing: 2

                // = the page's place in settingsStack; the order here is its own
                property int currentIndex: 10

                SidebarButton { objectName: "settingsGeneralTab"; width: 140; text: "General"; current: sidebar.currentIndex === 10; onClicked: sidebar.currentIndex = 10 }
                SidebarButton { objectName: "settingsEditingTab"; width: 140; text: "Editing"; current: sidebar.currentIndex === 5; onClicked: sidebar.currentIndex = 5 }
                SidebarButton { objectName: "settingsPlaybackTab"; width: 140; text: "Playback"; current: sidebar.currentIndex === 4; onClicked: sidebar.currentIndex = 4 }
                SidebarButton { objectName: "settingsTranscriptTab"; width: 140; text: "Transcript"; current: sidebar.currentIndex === 12; onClicked: sidebar.currentIndex = 12 }
                SidebarButton { objectName: "settingsProxyTab"; width: 140; text: "Proxy"; current: sidebar.currentIndex === 1; onClicked: sidebar.currentIndex = 1 }
                SidebarButton { objectName: "settingsCodecsTab"; width: 140; text: "Codecs"; current: sidebar.currentIndex === 6; onClicked: sidebar.currentIndex = 6 }
                SidebarButton { objectName: "settingsCacheTab"; width: 140; text: "Cache"; current: sidebar.currentIndex === 11; onClicked: sidebar.currentIndex = 11 }
                SidebarButton { objectName: "settingsAutosaveTab"; width: 140; text: "Autosave"; current: sidebar.currentIndex === 2; onClicked: sidebar.currentIndex = 2 }
                SidebarButton { objectName: "settingsKeyboardTab"; width: 140; text: "Keyboard"; current: sidebar.currentIndex === 3; onClicked: sidebar.currentIndex = 3 }
                SidebarButton { objectName: "settingsAiTab"; width: 140; text: "AI"; current: aiTabs.visible; onClicked: if (!aiTabs.visible) sidebar.currentIndex = 7 }
                SidebarButton { objectName: "settingsUpdatesTab"; width: 140; text: "Updates"; current: sidebar.currentIndex === 8; onClicked: sidebar.currentIndex = 8 }
                SidebarButton { objectName: "settingsDebugTab"; width: 140; text: "Debug"; current: sidebar.currentIndex === 0; onClicked: sidebar.currentIndex = 0 }
            }

            Rectangle {
                width: 1
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.left: sidebar.right
                anchors.leftMargin: 14
                color: settingsWindow.colorBorder
            }

            // AI has two pages
            InfoTabs {
                id: aiTabs
                objectName: "settingsAiTabs"
                visible: sidebar.currentIndex === 7 || sidebar.currentIndex === 9
                anchors.left: settingsStack.left
                anchors.right: parent.right
                anchors.top: parent.top
                fontSize: 13
                titles: ["Assistant (MCP)", "Models"]
                current: sidebar.currentIndex === 9 ? 1 : 0
                onPicked: function(i) { sidebar.currentIndex = i === 1 ? 9 : 7 }
            }

            // ---------------- Content ----------------
            StackLayout {
                id: settingsStack
                anchors.left: sidebar.right
                anchors.leftMargin: 29 // divider (1) + 14px gap on each side
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.topMargin: aiTabs.visible ? aiTabs.height + 12 : 0
                anchors.bottom: parent.bottom
                clip: true
                currentIndex: sidebar.currentIndex

                // --- Debug ---
                Item {
                    ColumnLayout {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        spacing: 8

                        CheckBox {
                            id: debugLogCheck
                            text: "Log editing operations to file"
                            checked: Backend.debugLoggingEnabled
                            onToggled: Backend.debugLoggingEnabled = checked
                            contentItem: Label {
                                text: debugLogCheck.text
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: debugLogCheck.indicator.width + debugLogCheck.spacing
                            }
                            ToolTip.visible: hovered
                            ToolTip.delay: 600
                            ToolTip.text: "Appends every timeline/bin action (drags, trims, deletes, effect changes) to the operation log."
                        }

                        Label {
                            Layout.fillWidth: true
                            text: Backend.operationLogPath()
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            font.family: "Monospace"
                            elide: Text.ElideMiddle
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10

                            Label {
                                text: "Current size: " + settingsWindow.logSizeText
                                color: settingsWindow.colorSubText
                                font.pixelSize: 11
                            }

                            Item { Layout.fillWidth: true }

                            Button {
                                text: "Clear Log"
                                onClicked: {
                                    Backend.clearOperationLog()
                                    settingsWindow.refreshLogInfo()
                                }
                            }
                        }

                        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; Layout.topMargin: 8; Layout.bottomMargin: 8; color: settingsWindow.colorPanel }

                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            text: "The messages of the program are kept for the last 10 starts:"
                            color: settingsWindow.colorText
                            font.pixelSize: 12
                        }
                        Label {
                            objectName: "settingsLogFolder"
                            Layout.fillWidth: true
                            text: ProblemReport.logFolder
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            font.family: "Monospace"
                            elide: Text.ElideMiddle
                        }
                        RowLayout {
                            spacing: 10
                            Button {
                                text: "Open Folder"
                                onClicked: Qt.openUrlExternally("file://" + ProblemReport.logFolder.split("/").map(encodeURIComponent).join("/"))
                            }
                            Button {
                                objectName: "settingsReportProblem"
                                text: "Report a Problem..."
                                onClicked: settingsWindow.reportProblem()
                            }
                        }
                    }
                }

                // --- Proxy ---
                Item {
                    ColumnLayout {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        spacing: 10

                        Label {
                            text: "Defaults for new projects"
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                        }

                        CheckBox {
                            id: proxyDefaultEnabledCheck
                            text: "Enable proxy editing by default"
                            onToggled: Backend.setSetting("proxy/defaultEnabled", checked)
                            contentItem: Label {
                                text: proxyDefaultEnabledCheck.text
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: proxyDefaultEnabledCheck.indicator.width + proxyDefaultEnabledCheck.spacing
                            }
                        }

                        GridLayout {
                            columns: 2
                            rowSpacing: 8
                            columnSpacing: 10
                            Layout.fillWidth: true

                            Label { text: "Resolution:"; color: settingsWindow.colorSubText; font.pixelSize: 12 }
                            ComboBox {
                                id: proxyDefaultResolutionCombo
                                Layout.preferredWidth: 160
                                Layout.preferredHeight: 28
                                model: ["1920x1080", "1280x720", "960x540", "640x360"]
                                onActivated: Backend.setSetting("proxy/defaultTargetResolution", currentText)
                                contentItem: Text { text: parent.displayText; color: settingsWindow.colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; font.pixelSize: 12 }
                                background: Rectangle { color: "#1d2023"; border.color: settingsWindow.colorBorder; radius: 2 }
                            }

                            Label { text: "Format:"; color: settingsWindow.colorSubText; font.pixelSize: 12 }
                            ComboBox {
                                id: proxyDefaultFormatCombo
                                Layout.preferredWidth: 260
                                Layout.preferredHeight: 28
                                model: settingsWindow.proxyFormatLabels
                                onActivated: Backend.setSetting("proxy/defaultFormat", settingsWindow.proxyFormatIds[currentIndex])
                                contentItem: Text { text: parent.displayText; color: settingsWindow.colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; font.pixelSize: 12 }
                                background: Rectangle { color: "#1d2023"; border.color: settingsWindow.colorBorder; radius: 2 }
                            }

                            Label { text: "Compute device:"; color: settingsWindow.colorSubText; font.pixelSize: 12 }
                            ComboBox {
                                id: proxyDefaultDeviceCombo
                                Layout.preferredWidth: 260
                                Layout.preferredHeight: 28
                                // Segment before the first "-", not a trailing
                                // "-<digits>" strip - see the same property in
                                // ProjectSettingsDialog.qml for why (the plan's
                                // future "nvidia-<uuid>"/"vaapi-<renderNode>"
                                // ids don't end in digits), and for the
                                // one-entry-per-vendor limitation this list
                                // inherits from detectGPUDevices().
                                property var deviceTokens: [""].concat(Backend.gpuDevices.map(function(d) { return d.id.split("-")[0] }))
                                model: ["Auto (prefer GPU)"].concat(Backend.gpuDevices.map(function(d) { return d.name + " (" + d.vendor + ")" }))
                                onActivated: Backend.setSetting("proxy/defaultComputeDevice", deviceTokens[currentIndex])
                                contentItem: Text { text: parent.displayText; color: settingsWindow.colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; font.pixelSize: 12 }
                                background: Rectangle { color: "#1d2023"; border.color: settingsWindow.colorBorder; radius: 2 }
                            }
                        }

                        CheckBox {
                            id: proxyDefaultPauseCheck
                            text: "Pause proxy generation during playback"
                            onToggled: Backend.setSetting("proxy/defaultPauseDuringPlayback", checked)
                            contentItem: Label {
                                text: proxyDefaultPauseCheck.text
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: proxyDefaultPauseCheck.indicator.width + proxyDefaultPauseCheck.spacing
                            }
                        }
                    }
                }

                // --- Autosave ---
                Item {
                    ColumnLayout {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        spacing: 10

                        Label {
                            text: "Recovery copy"
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                        }

                        CheckBox {
                            id: autosaveEnabledCheck
                            text: "Save a recovery copy automatically"
                            Component.onCompleted: {
                                var v = Backend.getSetting("autosave/enabled", true)
                                checked = (v === true || String(v) === "true")
                            }
                            onToggled: {
                                Backend.setSetting("autosave/enabled", checked)
                                settingsWindow.autosaveSettingsChanged()
                            }
                            contentItem: Label {
                                text: autosaveEnabledCheck.text
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: autosaveEnabledCheck.indicator.width + autosaveEnabledCheck.spacing
                            }
                        }

                        GridLayout {
                            columns: 2
                            rowSpacing: 8
                            columnSpacing: 10
                            Layout.fillWidth: true

                            Label { text: "Interval (seconds):"; color: settingsWindow.colorSubText; font.pixelSize: 12 }
                            SpinBox {
                                id: autosaveIntervalSpin
                                Layout.preferredWidth: 140
                                from: 10
                                to: 3600
                                stepSize: 10
                                editable: true
                                Component.onCompleted: {
                                    var v = parseInt(Backend.getSetting("autosave/intervalSec", 60))
                                    if (!isNaN(v)) value = Math.max(10, Math.min(3600, v))
                                }
                                onValueModified: {
                                    Backend.setSetting("autosave/intervalSec", value)
                                    settingsWindow.autosaveSettingsChanged()
                                }
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            text: "The recovery copy is written next to the project file (.gpucs.autosave). The project file itself is only changed by Save."
                        }
                    }
                }

                // --- Keyboard ---
                // Every application shortcut (Backend.shortcuts registry,
                // src/core/ShortcutManager.cpp). Changes apply and persist
                // immediately (app-wide QSettings "shortcuts/<id>").
                Item {
                    id: keyboardPage

                    property var rows: Backend.shortcuts.revision >= 0 ? Backend.shortcuts.actions() : []
                    readonly property var categories: ["Playback", "Navigation", "Clip Monitor", "Tracks", "Editing", "Clipboard", "View", "Colour", "File", "AI"]
                    property string filterText: ""
                    // Cell waiting for a key press ("" = none).
                    property string captureId: ""
                    property int captureSlot: -1
                    // Conflict question shown under the row of pendingId.
                    property string pendingId: ""
                    property int pendingSlot: -1
                    property string pendingSeq: ""
                    property string pendingOther: ""
                    property string message: ""
                    property bool confirmResetAll: false

                    function resetUiState() {
                        captureId = ""; captureSlot = -1
                        pendingId = ""; message = ""; confirmResetAll = false
                    }
                    function startCapture(id, slot) {
                        pendingId = ""; message = ""; confirmResetAll = false
                        captureId = id; captureSlot = slot
                    }
                    function cancelCapture() { captureId = ""; captureSlot = -1 }
                    function rowsOf(category) {
                        var f = filterText.trim().toLowerCase()
                        return rows.filter(function(r) {
                            if (r.category !== category) return false
                            if (f === "") return true
                            if (r.title.toLowerCase().indexOf(f) >= 0) return true
                            for (var i = 0; i < r.sequences.length; i++)
                                if (Backend.shortcuts.nativeText(r.sequences[i]).toLowerCase().indexOf(f) >= 0) return true
                            return false
                        })
                    }
                    function apply(id, slot, seq) {
                        var list = Backend.shortcuts.sequences(id).slice()
                        if (slot < list.length) list[slot] = seq
                        else list.push(seq)
                        var out = []
                        for (var i = 0; i < list.length; i++)
                            if (out.indexOf(list[i]) < 0) out.push(list[i])
                        if (!Backend.shortcuts.setSequences(id, out))
                            message = "Could not bind " + Backend.shortcuts.nativeText(seq) + "."
                    }
                    // Returns false while only a modifier is held (keep waiting).
                    function captured(id, slot, key, modifiers) {
                        var seq = Backend.shortcuts.sequenceFromKey(key, modifiers)
                        if (seq === "") return false
                        cancelCapture()
                        if (Backend.shortcuts.isRejected(seq)) {
                            message = Backend.shortcuts.nativeText(seq) + " cannot be used as a shortcut (Esc, Enter and Tab are reserved for dialogs and focus)."
                            return true
                        }
                        var other = Backend.shortcuts.conflict(seq, id)
                        if (other !== "") {
                            pendingId = id; pendingSlot = slot; pendingSeq = seq; pendingOther = other
                            return true
                        }
                        apply(id, slot, seq)
                        return true
                    }
                    function clearSlot(id, slot) {
                        var list = Backend.shortcuts.sequences(id).slice()
                        if (slot >= list.length) return
                        list.splice(slot, 1)
                        Backend.shortcuts.setSequences(id, list)
                    }
                    function replacePending() {
                        var rest = Backend.shortcuts.sequences(pendingOther).filter(function(s) { return s !== pendingSeq })
                        Backend.shortcuts.setSequences(pendingOther, rest)
                        var id = pendingId, slot = pendingSlot, seq = pendingSeq
                        pendingId = ""
                        apply(id, slot, seq)
                    }

                    ColumnLayout {
                        anchors.fill: parent
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            TextField {
                                id: shortcutFilterField
                                Layout.fillWidth: true
                                Layout.preferredHeight: 28
                                placeholderText: "Filter actions or keys..."
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                onTextChanged: keyboardPage.filterText = text
                                background: Rectangle { color: "#1d2023"; border.color: settingsWindow.colorBorder; radius: 2 }
                            }
                            Button {
                                text: "Reset all to defaults"
                                onClicked: { keyboardPage.resetUiState(); keyboardPage.confirmResetAll = true }
                            }
                        }

                        // Reset-all confirmation
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 38
                            visible: keyboardPage.confirmResetAll
                            color: settingsWindow.colorPanel
                            border.color: "#f0b030"
                            radius: 3
                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 10
                                anchors.rightMargin: 6
                                spacing: 8
                                Label {
                                    Layout.fillWidth: true
                                    text: "Reset ALL keyboard shortcuts to their defaults?"
                                    color: settingsWindow.colorText
                                    font.pixelSize: 12
                                    elide: Text.ElideRight
                                }
                                Button {
                                    text: "Reset all"
                                    onClicked: { Backend.shortcuts.resetAll(); keyboardPage.confirmResetAll = false }
                                }
                                Button {
                                    text: "Cancel"
                                    onClicked: keyboardPage.confirmResetAll = false
                                }
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            visible: keyboardPage.message !== ""
                            text: keyboardPage.message
                            color: "#f0b030"
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        }

                        Label {
                            Layout.fillWidth: true
                            text: "Click a key cell and press the new key. Backspace/Delete on a selected cell removes that key."
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                        }

                        Flickable {
                            id: shortcutList
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true
                            contentWidth: width
                            contentHeight: shortcutColumn.implicitHeight
                            boundsBehavior: Flickable.StopAtBounds
                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                            Column {
                                id: shortcutColumn
                                width: shortcutList.width - 14
                                spacing: 2

                                Repeater {
                                    model: keyboardPage.categories
                                    delegate: Column {
                                        id: categoryBlock
                                        width: shortcutColumn.width
                                        spacing: 2
                                        property var catRows: keyboardPage.rowsOf(modelData)
                                        visible: catRows.length > 0

                                        Label {
                                            text: modelData
                                            color: settingsWindow.colorHighlight
                                            font.pixelSize: 12
                                            font.bold: true
                                            topPadding: 8
                                            bottomPadding: 2
                                        }

                                        Repeater {
                                            model: categoryBlock.catRows
                                            delegate: Column {
                                                id: actionRow
                                                width: categoryBlock.width
                                                property var row: modelData
                                                spacing: 2

                                                RowLayout {
                                                    width: parent.width
                                                    height: 30
                                                    spacing: 6

                                                    Label {
                                                        Layout.fillWidth: true
                                                        text: actionRow.row.title
                                                        color: settingsWindow.colorText
                                                        font.pixelSize: 12
                                                        elide: Text.ElideRight
                                                    }

                                                    Repeater {
                                                        model: 2
                                                        delegate: Rectangle {
                                                            id: keyCell
                                                            readonly property int slot: index
                                                            readonly property string actionId: actionRow.row.id
                                                            readonly property var seqs: actionRow.row.sequences
                                                            readonly property bool capturing: keyboardPage.captureId === actionId
                                                                                              && keyboardPage.captureSlot === slot
                                                            Layout.preferredWidth: 170
                                                            Layout.preferredHeight: 26
                                                            radius: 2
                                                            activeFocusOnTab: true
                                                            color: capturing ? "#24465a" : (activeFocus ? "#3a3f44" : "#1d2023")
                                                            border.color: (capturing || activeFocus) ? settingsWindow.colorHighlight : settingsWindow.colorBorder
                                                            Accessible.role: Accessible.Button
                                                            Accessible.name: actionRow.row.title + " key " + (slot + 1)

                                                            Text {
                                                                anchors.fill: parent
                                                                anchors.leftMargin: 8
                                                                anchors.rightMargin: 4
                                                                verticalAlignment: Text.AlignVCenter
                                                                elide: Text.ElideRight
                                                                font.pixelSize: 12
                                                                text: keyCell.capturing ? "Press keys... (Esc to cancel)"
                                                                      : (keyCell.slot < keyCell.seqs.length
                                                                         ? Backend.shortcuts.nativeText(keyCell.seqs[keyCell.slot]) : "—")
                                                                color: keyCell.capturing ? settingsWindow.colorHighlight
                                                                      : (keyCell.slot < keyCell.seqs.length ? settingsWindow.colorText : settingsWindow.colorSubText)
                                                            }

                                                            MouseArea {
                                                                anchors.fill: parent
                                                                onClicked: {
                                                                    keyCell.forceActiveFocus()
                                                                    keyboardPage.startCapture(keyCell.actionId, keyCell.slot)
                                                                }
                                                            }

                                                            Keys.onPressed: function(event) {
                                                                if (keyCell.capturing) {
                                                                    event.accepted = true
                                                                    if (event.key === Qt.Key_Escape) { keyboardPage.cancelCapture(); return }
                                                                    keyboardPage.captured(keyCell.actionId, keyCell.slot, event.key, event.modifiers)
                                                                    return
                                                                }
                                                                var plain = (event.modifiers & (Qt.ShiftModifier | Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) === 0
                                                                if (plain && (event.key === Qt.Key_Backspace || event.key === Qt.Key_Delete)) {
                                                                    keyboardPage.clearSlot(keyCell.actionId, keyCell.slot)
                                                                    event.accepted = true
                                                                } else if (plain && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space)) {
                                                                    keyboardPage.startCapture(keyCell.actionId, keyCell.slot)
                                                                    event.accepted = true
                                                                }
                                                            }
                                                            onActiveFocusChanged: if (!activeFocus && capturing) keyboardPage.cancelCapture()
                                                        }
                                                    }

                                                    Button {
                                                        Layout.preferredWidth: 30
                                                        Layout.preferredHeight: 26
                                                        text: "↺"
                                                        enabled: !actionRow.row.isDefault
                                                        focusPolicy: Qt.NoFocus
                                                        Accessible.name: "Reset " + actionRow.row.title
                                                        ToolTip.visible: hovered
                                                        ToolTip.delay: 500
                                                        ToolTip.text: "Reset to default: " + (actionRow.row.defaults.length
                                                            ? actionRow.row.defaults.map(function(s) { return Backend.shortcuts.nativeText(s) }).join(", ")
                                                            : "none")
                                                        onClicked: { keyboardPage.resetUiState(); Backend.shortcuts.resetAction(actionRow.row.id) }
                                                    }
                                                }

                                                // Conflict question for this row
                                                Rectangle {
                                                    width: parent.width
                                                    height: 36
                                                    visible: keyboardPage.pendingId === actionRow.row.id
                                                    color: settingsWindow.colorPanel
                                                    border.color: "#f0b030"
                                                    radius: 3
                                                    RowLayout {
                                                        anchors.fill: parent
                                                        anchors.leftMargin: 10
                                                        anchors.rightMargin: 6
                                                        spacing: 8
                                                        Label {
                                                            Layout.fillWidth: true
                                                            text: Backend.shortcuts.nativeText(keyboardPage.pendingSeq) + " is already used by “"
                                                                  + Backend.shortcuts.title(keyboardPage.pendingOther) + "”. Replace?"
                                                            color: settingsWindow.colorText
                                                            font.pixelSize: 12
                                                            elide: Text.ElideRight
                                                        }
                                                        Button { text: "Replace"; onClicked: keyboardPage.replacePending() }
                                                        Button { text: "Cancel"; onClicked: keyboardPage.pendingId = "" }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // --- Playback ---
                Item {
                    ColumnLayout {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        spacing: 10

                        Label {
                            text: "Audio"
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                        }

                        CheckBox {
                            id: audioScrubCheck
                            text: "Audio scrub when stepping frames"
                            Component.onCompleted: {
                                var v = Backend.getSetting("audio/scrubOnStep", true)
                                checked = (v === true || String(v) === "true")
                            }
                            onToggled: Backend.setSetting("audio/scrubOnStep", checked)
                            contentItem: Label {
                                text: audioScrubCheck.text
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: audioScrubCheck.indicator.width + audioScrubCheck.spacing
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            text: "While paused, each single frame step (Left / Right arrow, key repeat, jog knob) plays a short piece of the audio at the new position. Other seeks and normal playback are not affected."
                        }

                        Label {
                            text: "Display"
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                        }

                        CheckBox {
                            id: forceX11Check
                            objectName: "forceX11Check"
                            text: "Force X11 (XWayland) on Wayland desktops - takes effect after restart"
                            Component.onCompleted: {
                                var v = Backend.getSetting("display/forceX11", false)
                                checked = (v === true || String(v) === "true")
                            }
                            onToggled: Backend.setSetting("display/forceX11", checked)
                            contentItem: Label {
                                text: forceX11Check.text
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: forceX11Check.indicator.width + forceX11Check.spacing
                            }
                        }

                        Label {
                            objectName: "currentPlatformLabel"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            text: "Current display platform: " + Backend.platformName
                                  + (Backend.platformName === "wayland" ? " (native Wayland)" : Backend.platformName === "xcb" ? " (X11 / XWayland)" : "")
                                  + ". On a non-Wayland desktop this setting has no effect. GCS_FORCE_X11=1 or QT_QPA_PLATFORM=xcb force X11 as well."
                        }

                        Label {
                            text: "Preview buffer"
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                        }

                        RowLayout {
                            spacing: 10
                            Label { text: "Pictures made ahead while playing:"; color: settingsWindow.colorSubText; font.pixelSize: 12 }
                            ComboBox {
                                id: pictureBufferCombo
                                objectName: "pictureBufferCombo"
                                Layout.preferredWidth: 300
                                Layout.preferredHeight: 28
                                textRole: "name"
                                readonly property var choices: [{ name: "Small (up to 256 MB)", mb: 256 }, { name: "Normal (up to 640 MB)", mb: 640 },
                                                                { name: "Large (2 seconds)", mb: 0 }]
                                readonly property int mb: choices[Math.max(0, currentIndex)].mb
                                model: choices
                                Component.onCompleted: {
                                    var v = Number(Backend.getSetting("playback/pictureBufferMb", 640))
                                    var i = choices.findIndex(function(c) { return c.mb === v })
                                    currentIndex = i >= 0 ? i : 1
                                }
                                onActivated: Backend.setSetting("playback/pictureBufferMb", mb)
                                contentItem: Text { text: parent.displayText; color: settingsWindow.colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; font.pixelSize: 12; elide: Text.ElideRight }
                                background: Rectangle { color: "#1d2023"; border.color: settingsWindow.colorBorder; radius: 2 }
                            }
                        }

                        Label {
                            objectName: "pictureBufferText"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            readonly property string here: {
                                var e = root.timelineEngineRef, _ = settingsWindow.visible   // (the frame rate has no signal: read when shown)
                                if (!root.isProjectOpen || !e || !(e.canvasWidth > 0) || !(e.canvasFps() > 0)) return ""
                                var most = Math.ceil(2 * e.canvasFps()), n = e.pictureBuffer(e.canvasWidth, e.canvasHeight, pictureBufferCombo.mb)
                                n = n === 0 ? most : Math.min(n, most)
                                return " On the open timeline (" + e.canvasWidth + "x" + e.canvasHeight + "): " + n + " pictures, " + (n / e.canvasFps()).toFixed(1) + " s, "
                                       + Math.round(n * e.canvasWidth * e.canvasHeight * 4 / 1048576) + " MB."
                            }
                            text: "They take video memory (in CPU mode: memory). Small leaves more of it free, but with a 4K timeline playback can stop for a moment at transitions and nested timelines. Works from the next time you press Play." + here
                        }

                        Label {
                            text: "Thumbnails (timeline filmstrip and Colour tab)"
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                        }

                        CheckBox {
                            objectName: "timelineThumbnailsCheck"
                            text: "Timeline thumbnails (filmstrip on video clips)"
                            checked: Backend.timelineThumbnails
                            onToggled: Backend.timelineThumbnails = checked
                            contentItem: Label {
                                text: parent.text
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: parent.indicator.width + parent.spacing
                            }
                        }

                        RowLayout {
                            spacing: 10
                            Label { text: "Thumbnail decoding device:"; color: settingsWindow.colorSubText; font.pixelSize: 12 }
                            ComboBox {
                                id: thumbDeviceCombo
                                objectName: "thumbDeviceCombo"
                                Layout.fillWidth: true
                                Layout.minimumWidth: 100
                                Layout.maximumWidth: 420
                                Layout.preferredHeight: 28
                                textRole: "name"
                                property var choices: Backend.thumbnailDeviceChoices()
                                model: choices
                                function syncFromSetting() {
                                    choices = Backend.thumbnailDeviceChoices()
                                    var id = Backend.thumbnailDecodeDevice
                                    var i = -1
                                    for (var k = 0; k < choices.length; k++) if (choices[k].id === id) i = k
                                    currentIndex = i >= 0 ? i : 0   // a vanished device shows as Automatic
                                }
                                Component.onCompleted: syncFromSetting()
                                onActivated: Backend.thumbnailDecodeDevice = choices[currentIndex].id
                                Connections {
                                    target: Backend
                                    function onGpuDevicesChanged() { thumbDeviceCombo.syncFromSetting() }
                                }
                                contentItem: Text { text: parent.displayText; color: settingsWindow.colorText; verticalAlignment: Text.AlignVCenter; leftPadding: 8; font.pixelSize: 12; elide: Text.ElideRight }
                                background: Rectangle { color: "#1d2023"; border.color: settingsWindow.colorBorder; radius: 2 }
                            }
                        }

                        Label {
                            objectName: "thumbDeviceHint"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            text: "Which device decodes the video frames for the timeline filmstrip and the Colour tab's thumbnail strip. Applies to new thumbnails. "
                                  + "A format the chosen device cannot decode falls back to the CPU. "
                                  + "In CPU mode (CPU backend selected) thumbnails are always decoded on the CPU, whatever is chosen here."
                                  + (Backend.cpuMode ? "\n\nCPU mode is active now: thumbnails are decoded on the CPU." : "")
                        }
                    }
                }

                // --- Editing ---
                Item {
                    ColumnLayout {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        spacing: 10

                        Label {
                            text: "Transitions"
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                        }

                        RowLayout {
                            spacing: 10
                            Label { text: "Default transition duration (seconds):"; color: settingsWindow.colorSubText; font.pixelSize: 12 }
                            TextField {
                                id: defTransField
                                objectName: "defaultTransitionDurationField"
                                Layout.preferredWidth: 90
                                color: settingsWindow.colorText
                                selectByMouse: true
                                validator: RegularExpressionValidator { regularExpression: /^[0-9]{0,4}([.,][0-9]{0,2})?$/ }
                                Component.onCompleted: {
                                    var v = parseFloat(Backend.getSetting("editing/defaultTransitionDuration", 2.0))
                                    text = (isNaN(v) || v <= 0 ? 2.0 : v).toFixed(2)
                                }
                                function commit() {
                                    var v = parseFloat(text.replace(",", "."))
                                    if (isNaN(v) || v <= 0) v = 2.0
                                    Backend.setSetting("editing/defaultTransitionDuration", v)
                                    text = v.toFixed(2)
                                }
                                onEditingFinished: commit()
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            text: "Length of newly added transitions. Existing transitions keep their own length; resize them by dragging their ends on the timeline or on the Transition tab."
                        }

                        Label {
                            Layout.topMargin: 10
                            text: "Undo history"
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                        }

                        CheckBox {
                            id: keepHistoryCheck
                            objectName: "keepHistoryCheck"
                            text: "Keep the undo / redo history after exit"
                            Component.onCompleted: checked = String(Backend.getSetting("history/keepAfterExit", true)) === "true"
                            onToggled: Backend.setSetting("history/keepAfterExit", checked)
                            contentItem: Label {
                                text: keepHistoryCheck.text
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: keepHistoryCheck.indicator.width + keepHistoryCheck.spacing
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            text: "Saved together with the project, in its cache folder. When this is off, the next save deletes the kept history."
                        }
                    }
                }

                // --- Codecs ---
                // Live status from the Codecs singleton (src/core/CodecCheck.h):
                // which codec-dependent features work with the registered
                // GStreamer plugins and what to install otherwise.
                Item {
                    ScrollView {
                        id: codecsScroll
                        anchors.fill: parent
                        contentWidth: availableWidth
                        clip: true

                        ColumnLayout {
                            width: codecsScroll.availableWidth
                            spacing: 10

                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: settingsWindow.colorSubText
                                font.pixelSize: 11
                                text: Codecs.pluginMode === "native"
                                      ? "GStreamer " + Codecs.gstreamerVersion + ". Software H.264/H.265/AAC codecs come from the GStreamer installation this build runs against."
                                      : "GStreamer " + Codecs.gstreamerVersion + " (bundled). This package does not include patent-encumbered software codecs (H.264/H.265/AAC); it uses the ones your distribution provides (gst-libav, x264, OpenH264, ...). GPU decoding/encoding (NVDEC/NVENC, VA-API) is bundled."
                            }

                            CodecStatusList {
                                Layout.fillWidth: true
                                textColor: settingsWindow.colorText
                                dimColor: settingsWindow.colorSubText
                                panelColor: settingsWindow.colorPanel
                                borderColor: settingsWindow.colorBorder
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 10
                                Label {
                                    id: recheckInfo
                                    Layout.fillWidth: true
                                    color: settingsWindow.colorSubText
                                    font.pixelSize: 11
                                    text: ""
                                }
                                Button {
                                    objectName: "codecsRecheckButton"
                                    text: "Re-check"
                                    onClicked: {
                                        recheckInfo.text = "Rescanning plugins\u2026"
                                        Qt.callLater(function() {
                                            Codecs.recheck()
                                            recheckInfo.text = "Checked " + new Date().toLocaleTimeString(Qt.locale(), "HH:mm:ss")
                                        })
                                    }
                                }
                            }
                        }
                    }
                }

                // --- AI (MCP) ---
                // Everything here drives the AiControl singleton
                // (src/core/ai/AiControl.h); keys: ai/enableForNewWindows,
                // ai/readOnlyForNewWindows, ai/askBeforeConnect.
                Item {
                    id: aiPageRoot
                    objectName: "aiSettingsPage"
                    ScrollView {
                        id: aiScroll
                        anchors.fill: parent
                        contentWidth: availableWidth
                        clip: true
                        ScrollBar.vertical.policy: ScrollBar.AlwaysOn

                        ColumnLayout {
                            id: aiCol
                            // Leave room for the always-visible scrollbar.
                            width: aiScroll.availableWidth - 16
                            spacing: 10

                            component AiSwitch: CheckBox {
                                id: aiSw
                                Layout.fillWidth: true
                                topPadding: 0
                                bottomPadding: 0
                                implicitHeight: 26
                                contentItem: Label {
                                    text: aiSw.text
                                    color: aiSw.enabled ? settingsWindow.colorText : settingsWindow.colorSubText
                                    font.pixelSize: 12
                                    wrapMode: Text.WordWrap
                                    verticalAlignment: Text.AlignVCenter
                                    leftPadding: aiSw.indicator.width + aiSw.spacing
                                }
                            }

                            component AiHeading: Label {
                                color: settingsWindow.colorText
                                font.pixelSize: 13
                                font.bold: true
                                Layout.topMargin: 6
                            }

                            // Read-only monospace box + Copy button.
                            component CopyBox: ColumnLayout {
                                id: cb
                                property string boxName: ""
                                property string value: ""
                                property bool copied: false
                                Layout.fillWidth: true
                                spacing: 4
                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: boxText.implicitHeight + 14
                                    color: settingsWindow.colorPanel
                                    border.color: settingsWindow.colorBorder
                                    radius: 3
                                    TextEdit {
                                        id: boxText
                                        objectName: cb.boxName
                                        anchors.fill: parent
                                        anchors.margins: 7
                                        readOnly: true
                                        selectByMouse: true
                                        wrapMode: TextEdit.WrapAnywhere
                                        text: cb.value
                                        color: settingsWindow.colorText
                                        font.family: "Monospace"
                                        font.pixelSize: 11
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 10
                                    Button {
                                        objectName: cb.boxName + "Copy"
                                        text: "Copy"
                                        onClicked: {
                                            Codecs.copyToClipboard(cb.value)
                                            cb.copied = true
                                            copiedReset.restart()
                                        }
                                    }
                                    Label {
                                        objectName: cb.boxName + "Copied"
                                        text: cb.copied ? "Copied to clipboard" : ""
                                        color: "#6cc070"
                                        font.pixelSize: 11
                                    }
                                    Item { Layout.fillWidth: true }
                                    Timer { id: copiedReset; interval: 2000; onTriggered: cb.copied = false }
                                }
                            }

                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: settingsWindow.colorSubText
                                font.pixelSize: 11
                                text: "AI (MCP) access lets an AI assistant such as Claude Code read and edit the project open in this window, "
                                      + "through a local connection on this computer only (no network port). Every edit is an undo step. "
                                      + "Note: tool results can contain absolute file paths (project, media and cache folders), and these are sent to the AI client "
                                      + "and, if it uses a cloud model, to that provider."
                            }

                            AiHeading { text: "Access" }
                            AiSwitch {
                                id: aiMasterSwitch
                                objectName: "aiMasterSwitch"
                                text: "Enable AI (MCP) access"
                                checked: AiControl.enableForNewWindows
                                onToggled: {
                                    AiControl.enableForNewWindows = checked
                                    // The master switch also governs this window.
                                    AiControl.serverEnabled = checked
                                }
                            }
                            AiSwitch {
                                id: aiWindowSwitch
                                objectName: "aiWindowSwitch"
                                text: "MCP server for this window"
                                enabled: AiControl.enableForNewWindows
                                checked: AiControl.serverEnabled
                                onToggled: AiControl.serverEnabled = checked
                            }
                            AiSwitch {
                                objectName: "aiAskSwitch"
                                text: "Ask before an AI client connects"
                                checked: AiControl.askBeforeConnect
                                onToggled: AiControl.askBeforeConnect = checked
                            }
                            AiSwitch {
                                objectName: "aiReadOnlySwitch"
                                text: "Read-only mode (hide edit tools)"
                                checked: AiControl.readOnly
                                onToggled: {
                                    AiControl.readOnly = checked
                                    AiControl.readOnlyForNewWindows = checked
                                }
                            }

                            AiHeading { text: "This window" }
                            GridLayout {
                                Layout.fillWidth: true
                                columns: 2
                                columnSpacing: 12
                                rowSpacing: 4
                                Label { text: "Process ID"; color: settingsWindow.colorSubText; font.pixelSize: 11 }
                                Label { objectName: "aiPidText"; text: String(AiControl.pid); color: settingsWindow.colorText; font.pixelSize: 11 }
                                Label { text: "Socket"; color: settingsWindow.colorSubText; font.pixelSize: 11; Layout.alignment: Qt.AlignTop }
                                Label {
                                    objectName: "aiSocketText"
                                    Layout.fillWidth: true
                                    text: AiControl.socketPath !== "" ? AiControl.socketPath : "(server off)"
                                    color: settingsWindow.colorText
                                    font.pixelSize: 11
                                    font.family: "Monospace"
                                    wrapMode: Text.WrapAnywhere
                                }
                                Label { text: "Clients"; color: settingsWindow.colorSubText; font.pixelSize: 11; Layout.alignment: Qt.AlignTop }
                                Label {
                                    objectName: "aiClientsText"
                                    Layout.fillWidth: true
                                    text: AiControl.clientCount + " of 4 connected"
                                    color: settingsWindow.colorText
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                }
                                Label { text: "Approved"; color: settingsWindow.colorSubText; font.pixelSize: 11; Layout.alignment: Qt.AlignTop }
                                Label {
                                    objectName: "aiApprovedText"
                                    Layout.fillWidth: true
                                    text: AiControl.approvedClients.length > 0 ? AiControl.approvedClients.join(", ") : "none (this run)"
                                    color: settingsWindow.colorText
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                }
                            }
                            // the connections one by one; the times are read again every 10 s while shown
                            Repeater {
                                id: aiConnections
                                property int turn: 0
                                model: { var _ = turn + AiControl.clientCount; return AiControl.connections() }
                                function ago(ms) {
                                    var m = Math.floor((Date.now() - ms) / 60000)
                                    return m < 1 ? "less than a minute" : m < 60 ? m + " min" : Math.floor(m / 60) + " h " + (m % 60) + " min"
                                }
                                Rectangle {
                                    id: aiConn
                                    required property var modelData
                                    required property int index
                                    objectName: "aiConnection" + index
                                    Layout.fillWidth: true
                                    implicitHeight: aiConnRow.implicitHeight + 12
                                    radius: 4
                                    color: "transparent"
                                    border.color: Qt.rgba(settingsWindow.colorSubText.r, settingsWindow.colorSubText.g, settingsWindow.colorSubText.b, 0.4)
                                    RowLayout {
                                        id: aiConnRow
                                        anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 10; rightMargin: 8 }
                                        spacing: 10
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 2
                                            Label { text: aiConn.modelData.name; color: settingsWindow.colorText; font.pixelSize: 12; font.bold: true; elide: Text.ElideRight; Layout.fillWidth: true }
                                            Label {
                                                objectName: "aiConnectionPurpose" + aiConn.index
                                                Layout.fillWidth: true
                                                textFormat: Text.PlainText
                                                text: aiConn.modelData.purpose !== "" ? aiConn.modelData.purpose : "Has not said yet what it is here for"
                                                color: aiConn.modelData.purpose !== "" ? settingsWindow.colorText : settingsWindow.colorSubText
                                                font.pixelSize: 12
                                                font.italic: aiConn.modelData.purpose === ""
                                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                                            }
                                            Label {
                                                objectName: "aiConnectionText" + aiConn.index
                                                Layout.fillWidth: true
                                                text: "Connected since " + Qt.formatDateTime(new Date(aiConn.modelData.since), "yyyy-MM-dd HH:mm") + " (" + aiConnections.ago(aiConn.modelData.since) + ")"
                                                      + "\nLast request: " + (aiConn.modelData.lastAt > 0 ? aiConn.modelData.lastTool + ", " + aiConnections.ago(aiConn.modelData.lastAt) + " ago" : "none yet")
                                                      + "\nProcess " + aiConn.modelData.pid + (aiConn.modelData.folder !== "" ? " in " + aiConn.modelData.folder : "")
                                                color: settingsWindow.colorSubText
                                                font.pixelSize: 11
                                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                                            }
                                        }
                                        Button {
                                            objectName: "aiDisconnect" + aiConn.index
                                            text: "Disconnect"
                                            onClicked: AiControl.disconnectClient(aiConn.modelData.id)
                                        }
                                    }
                                }
                            }
                            Timer { interval: 10000; repeat: true; running: aiPageRoot.visible && settingsWindow.visible && AiControl.clientCount > 0; triggeredOnStart: true; onTriggered: aiConnections.turn++ }
                            Label {
                                Layout.fillWidth: true
                                visible: AiControl.clientCount > 0
                                text: "Every conversation of an AI program makes a connection of its own. A disconnected one stays away from this window until it is started again (in Claude Code: /mcp, Reconnect)."
                                color: settingsWindow.colorSubText
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                            }
                            RowLayout {
                                spacing: 10
                                Button {
                                    objectName: "aiDisconnectAll"
                                    text: "Disconnect all"
                                    enabled: AiControl.clientCount > 0
                                    onClicked: AiControl.disconnectClients()
                                }
                                Button {
                                    objectName: "aiForgetApprovals"
                                    text: "Forget approvals"
                                    enabled: AiControl.approvedClients.length > 0
                                    onClicked: AiControl.forgetApprovals()
                                }
                            }

                            AiHeading { text: "Connect Claude Code" }
                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: settingsWindow.colorSubText
                                font.pixelSize: 11
                                text: "Run this once in a terminal. With --scope local the connection is available only in the project folder you run it from."
                            }
                            CopyBox { boxName: "aiCommandBox"; value: AiControl.clientCommand }

                            AiHeading { text: "Other MCP clients" }
                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: settingsWindow.colorSubText
                                font.pixelSize: 11
                                text: "Configuration for any client that starts MCP servers from a command:"
                            }
                            CopyBox { boxName: "aiJsonBox"; value: AiControl.clientJson }
                            Item { Layout.preferredHeight: 4 }
                        }
                    }
                }

                // --- Updates ---
                Item {
                    ColumnLayout {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        spacing: 8
                        CheckBox {
                            id: updatesCheck
                            objectName: "settingsUpdatesCheck"
                            text: "Look for a new version at the start (once a day)"
                            checked: Updates.enabled
                            onToggled: { Updates.enabled = checked; checked = Qt.binding(function() { return Updates.enabled }) }
                            contentItem: Label {
                                text: updatesCheck.text
                                color: settingsWindow.colorText
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                                leftPadding: updatesCheck.indicator.width + updatesCheck.spacing
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            text: "Only the public list of releases on GitHub is read. Nothing about you or your projects is sent, and nothing is downloaded or installed by itself. Help > Check for Updates asks at any time."
                        }
                    }
                }

                // --- AI Models ---
                AiModelsPage {
                    id: aiModelsPage
                    objectName: "aiModelsPage"
                    colorPanel: settingsWindow.colorPanel
                    colorText: settingsWindow.colorText
                    colorSubText: settingsWindow.colorSubText
                    colorHighlight: settingsWindow.colorHighlight
                    colorBorder: settingsWindow.colorBorder
                }

                // --- General ---
                Item {
                    objectName: "generalSettingsPage"
                    RowLayout {
                        width: parent.width
                        spacing: 10
                        Label { text: "Language"; color: settingsWindow.colorText; font.pixelSize: 12 }
                        // The program is not translated yet: only what exists is offered.
                        ComboBox {
                            objectName: "settingsLanguage"
                            readonly property var codes: ["en"]
                            Layout.preferredWidth: 200
                            model: ["English"]
                            currentIndex: Math.max(0, codes.indexOf(Backend.getSetting("general/language", "en")))
                            onActivated: Backend.setSetting("general/language", codes[currentIndex])
                        }
                        Item { Layout.fillWidth: true }
                    }
                }

                // --- Cache: what all projects share (a project's own: Project Settings > Cache) ---
                CacheView {
                    id: sharedCache
                    objectName: "sharedCachePage"
                    readonly property bool shown: settingsWindow.visible && sidebar.currentIndex === 11
                    heading: "Shared by all projects"
                    expanded: ({ "models": true })
                    usage: SharedStorage.usage
                    scanning: SharedStorage.busy
                    freeBytes: SharedStorage.freeBytes
                    folder: SharedStorage.folder
                    colorBackground: settingsWindow.colorBackground
                    colorText: settingsWindow.colorText
                    colorBorder: settingsWindow.colorBorder
                    onShownChanged: if (shown) SharedStorage.refresh()
                    onRefreshRequested: SharedStorage.refresh()
                    onEmptyRequested: function(kind, key) { SharedStorage.empty(kind, key) }
                    kindColor: function(kind) {
                        return { models: "#9a7bd6", runtimes: "#d65f8a", qml: "#3fb97a", plugins: "#7a7c7f", log: "#e0a030", reports: "#da4453" }[kind] || "#7a7c7f"
                    }
                    consequence: function(kind, key, active) {
                        return kind === "models" ? "they can be downloaded again in AI > Models." : kind === "qml" || kind === "old" ? "the program makes them again, its next start takes longer."
                             : kind === "reports" ? "do not delete them while a problem is being looked into." : "the log starts again from here."
                    }
                }

                // --- Transcript: its look over the monitors' pictures ---
                Item {
                    objectName: "transcriptSettingsPage"
                    id: transcriptPage
                    readonly property var store: root.transcripts
                    readonly property var look: store.look
                    ColumnLayout {
                        anchors { left: parent.left; right: parent.right; top: parent.top }
                        spacing: 12
                        CheckBox {
                            id: onMonitors
                            objectName: "settingsTranscriptOn"
                            text: "Show the transcript on the monitors"
                            checked: transcriptPage.store.onMonitors
                            onToggled: transcriptPage.store.setOnMonitors(checked)
                            contentItem: Label { text: onMonitors.text; color: settingsWindow.colorText; font.pixelSize: 12; verticalAlignment: Text.AlignVCenter
                                                 leftPadding: onMonitors.indicator.width + onMonitors.spacing }
                        }
                        SubtitleLookEditor {
                            look: transcriptPage.look
                            colorText: settingsWindow.colorText; colorSubText: settingsWindow.colorSubText
                            onChange: function(values) { transcriptPage.store.setLook(values) }
                        }
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: settingsWindow.colorSubText
                            font.pixelSize: 11
                            text: "The text is only shown on the Clip Monitor and the Project Monitor. It is not in the rendered video."
                        }
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            Item { Layout.fillWidth: true }

            Button {
                id: closeButton
                text: "Close"
                onClicked: settingsWindow.close()
            }
        }
    }
}
