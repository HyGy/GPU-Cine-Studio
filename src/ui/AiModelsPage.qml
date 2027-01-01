import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "components"

// Settings > AI > Models: see, download, check, test and delete the AI models.
// Pure view of the AiModels and AiWorker singletons (src/core/ml/).
Item {
    id: page

    property color colorPanel: "#232629"
    property color colorText: "#eff0f1"
    property color colorSubText: "#a0a4a8"
    property color colorHighlight: "#3daee9"
    property color colorBorder: "#5d6066"
    readonly property color colorGood: "#6cc070"
    readonly property color colorBad: "#da4453"

    // Another window of the program may have changed the folder.
    onVisibleChanged: {
        if (visible) { AiModels.refresh(); refresh(); return }
        downloadQuestion.close()
        deleteQuestion.close()
        originalQuestion.close()
    }

    function stateText(m) {
        switch (m.state) {
        case "downloading": return m.waiting ? "Waiting for the other download" : "Downloading"
        case "checking": return "Checking"
        case "converting": return "Making the faster version"
        case "ready": return "Ready"
        case "damaged": return "Damaged"
        case "failed": return "Download failed"
        }
        return m.partial ? "Not complete" : "Not downloaded"
    }
    function stateColor(m) {
        if (m.state === "ready") return colorGood
        if (m.state === "damaged" || m.state === "failed") return colorBad
        return m.state === "absent" ? colorSubText : colorHighlight
    }

    component Dim: Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: page.colorSubText
        font.pixelSize: 11
    }

    component PageButton: Button {
        leftPadding: 10
        rightPadding: 10
    }

    component Link: Label {
        id: link
        property string url: ""
        color: page.colorHighlight
        font.pixelSize: 11
        font.underline: linkMouse.containsMouse
        Accessible.role: Accessible.Link
        Accessible.name: text
        MouseArea {
            id: linkMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: Qt.openUrlExternally(link.url)
        }
        ToolTip.visible: linkMouse.containsMouse
        ToolTip.delay: 600
        ToolTip.text: url
    }

    component Question: Popup {
        id: question
        property var item: null
        property alias title: questionTitle.text
        property string acceptText: ""
        property string acceptName: ""
        default property alias content: questionBody.data
        signal accepted()
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(460, page.Window.width - 40)
        modal: true
        focus: true
        padding: 16
        closePolicy: Popup.NoAutoClose
        background: Rectangle { color: "#31363b"; border.color: page.colorBorder; radius: 4 }
        contentItem: ColumnLayout {
            spacing: 10
            // (the window's own Esc shortcut is off while a modal popup is open)
            Shortcut {
                sequences: [StandardKey.Cancel]
                enabled: question.opened
                onActivated: question.close()
            }
            Label {
                id: questionTitle
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: page.colorText
                font.pixelSize: 14
                font.bold: true
            }
            ColumnLayout { id: questionBody; Layout.fillWidth: true; spacing: 8 }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 8
                Item { Layout.fillWidth: true }
                PageButton { text: "Cancel"; objectName: question.acceptName + "Cancel"; onClicked: question.close() }
                PageButton {
                    text: question.acceptText
                    objectName: question.acceptName
                    onClicked: { question.close(); question.accepted() }
                }
            }
        }
    }

    Question {
        id: downloadQuestion
        objectName: "aiDownloadQuestion"
        title: item ? "Download " + item.info.name + "?" : ""
        acceptText: item ? "Download " + item.downloadSize : ""
        acceptName: "aiDownloadAccept"
        onAccepted: { AiModels.download(item.modelId); if (item.info.family !== "") page.show(item.modelId) }
        // (a Column: a Layout can keep a pointer to a deleted delegate while it is hidden, Qt 6.4)
        Column {
            Layout.fillWidth: true
            spacing: 8
            Repeater {
                model: downloadQuestion.item ? downloadQuestion.item.toDownload : []
                delegate: ColumnLayout {
                    width: parent.width
                    spacing: 1
                    RowLayout {
                        Layout.fillWidth: true
                        Label {
                            Layout.fillWidth: true
                            text: modelData.name
                            color: page.colorText
                            font.pixelSize: 12
                            elide: Text.ElideRight
                        }
                        Label { text: modelData.size; color: page.colorText; font.pixelSize: 12 }
                    }
                    RowLayout {
                        spacing: 4
                        Label { text: "From " + modelData.host + ". Licence:"; color: page.colorSubText; font.pixelSize: 11 }
                        Link { text: modelData.licence; url: modelData.licenceUrl }
                    }
                }
            }
        }
        Dim { text: "Nothing about you or your projects is sent." }
    }

    Question {
        id: deleteQuestion
        objectName: "aiDeleteQuestion"
        title: item ? "Delete " + item.info.name + "?" : ""
        acceptText: "Delete"
        acceptName: "aiDeleteAccept"
        onAccepted: AiModels.remove(item.modelId)
        Dim { text: "Its files are removed from this computer. What runs it is removed too, unless another model needs it. You can download it again at any time." }
    }

    Question {
        id: originalQuestion
        objectName: "aiOriginalQuestion"
        title: item ? "Delete the original of " + item.info.name + "?" : ""
        acceptText: "Delete"
        acceptName: "aiOriginalAccept"
        onAccepted: AiModels.removeOriginal(item.modelId)
        Dim { text: "The faster version stays and is used. To have the original again, " + (originalQuestion.item ? originalQuestion.item.half.originalSize : "") + " must be downloaded again." }
    }

    readonly property bool asking: downloadQuestion.opened || deleteQuestion.opened || originalQuestion.opened
    readonly property string questionText: downloadQuestion.opened ? "download " + downloadQuestion.item.modelId : deleteQuestion.opened ? "delete " + deleteQuestion.item.modelId : ""
    function question(id, action) { var q = action === "delete" ? deleteQuestion : downloadQuestion; q.item = AiModels.item(id); q.open() }

    // The groups: what the models are for. A new kind gets its own line here.
    readonly property var kinds: [
        { name: "Transcript", tasks: ["speech"], use: "Used by the Transcript tab under the Clip Monitor (Editing and Logging)." },
        { name: "Sound", tasks: ["clean-voice"], use: "Used by the Clean Voice effect: Editing, Effects, Audio Effects." },
        { name: "Colour", tasks: ["auto-balance"], use: "Used by the A button of the Primaries on the Colour tab: the arrow beside it chooses the model." },
        { name: "Object Mask", tasks: ["object-mask", "mask-edges"], use: "Used by the Object Mask palette of the Colour tab: click an object in the picture, a SAM model finds it and follows it through the clip. ViTMatte makes the edges of that mask finer (Fine edges)." },
        { name: "Stabilisation", tasks: ["stabilise", "picture-parts", "depth", "motion"], use: "For the Stabilisation tab under the Clip Monitor (Logging). One of each kind is enough: parts of the picture (sky, road, vehicle), distance, motion. With several of a kind the tab has a list to choose from." },
        { name: "Other", tasks: [], use: "" }
    ]
    function kindOf(m) { for (var i = 0; i < kinds.length - 1; i++) if (kinds[i].tasks.indexOf(m.info.task) >= 0) return i; return kinds.length - 1 }
    readonly property var filled: kinds.map(function(k, i) { return i }).filter(function(i) { return AiModels.models.some(function(m) { return kindOf(m) === i }) })
    readonly property var groups: kinds.map(function(k, i) { return i }).filter(function(i) { return kinds[i].always || filled.indexOf(i) >= 0 })
    property int picked: 0
    readonly property int group: groups.indexOf(picked) >= 0 ? picked : filled.length > 0 ? filled[0] : 0
    onGroupChanged: { refresh(); scroll.contentItem.contentY = 0 }

    // The cards: every model of the group, but of a family with one for each language only
    // those that are here or on their way (the others have a box of their own below).
    property var shown: []
    readonly property var languages: AiModels.models.filter(function(m) { return m.info.family === "buzzasr" })
    function refresh() {
        var l = AiModels.models.filter(function(m) { return kindOf(m) === group && (m.info.family === "" || m.state !== "absent" || m.partial) })
        if (l.length !== shown.length || l.some(function(m, i) { return m !== shown[i] })) shown = l
    }
    Component.onCompleted: refresh()
    Connections { target: AiModels; function onModelsChanged() { page.refresh() } function onUsedChanged() { page.refresh() } }

    // To this model, or the first one of this kind; the cards get their places
    // only when the window is there for the first time.
    property string wanted: ""
    function show(what) {
        refresh()
        var one = AiModels.item(what)
        if (one && shown.indexOf(one) < 0) {        // not here: its language in the box
            var codes = one.info.language.split(","), code = codes.indexOf(root.transcripts.language) >= 0 ? root.transcripts.language : codes[0]
            if (one.info.family === "buzzasr") moreLanguage.currentIndex = languages.indexOf(one)
            else if (one.info.family === "tinyasr") tinyLanguage.currentIndex = tiny.languages.findIndex(function(l) { return l.code === code })
        }
        var m = AiModels.models.filter(function(m) { return m.modelId === what || m.info.task === what })[0]
        if (m) picked = kindOf(m)
        else { var k = kinds.findIndex(function(x) { return x.tasks.indexOf(what) >= 0 }); if (k >= 0) picked = k }
        wanted = what
        toWanted.restart()
    }
    Timer { id: toWanted; interval: 60; onTriggered: page.goTo(page.wanted) }
    function goTo(what) {
        var c = null
        for (var i = 0; i < cards.count && !c; i++) if (cards.itemAt(i).info.task === what || cards.itemAt(i).m.modelId === what) c = cards.itemAt(i)
        var f = scroll.contentItem
        var one = AiModels.item(what)
        if (!c && one && one.info.family !== "") c = one.info.family === "buzzasr" ? more : tiny
        if (c) f.contentY = Math.max(0, Math.min(f.contentHeight - f.height, c.mapToItem(f.contentItem, 0, 0).y))
    }

    component Where: ComboBox {
        id: where
        property string device: ""
        signal chosen(string device)
        implicitHeight: 24
        font.pixelSize: 11
        model: AiModels.devices
        textRole: "name"
        // a GPU that is no longer in the computer: that of the top bar is used
        currentIndex: Math.max(0, AiModels.devices.findIndex(function(d) { return d.id === where.device }))
        onActivated: function(i) { where.chosen(AiModels.devices[i].id) }
    }

    InfoTabs {
        id: groupTabs
        objectName: "aiGroups"
        prefix: "aiGroup_"
        anchors { left: parent.left; right: parent.right; top: parent.top }
        fontSize: 12
        titles: page.groups.map(function(i) { return page.kinds[i].name })
        current: page.groups.indexOf(page.group)
        onPicked: function(i) { page.picked = page.groups[i] }
    }

    ScrollView {
        id: scroll
        objectName: "aiModelsScroll"
        anchors { left: parent.left; right: parent.right; top: groupTabs.bottom; topMargin: 10; bottom: parent.bottom }
        contentWidth: availableWidth
        clip: true
        ScrollBar.vertical.policy: ScrollBar.AsNeeded

        ColumnLayout {
            width: scroll.availableWidth - 16   // room for the scroll bar
            spacing: 10

            Label {
                objectName: "aiModelsUse"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: page.colorText
                font.pixelSize: 12
                visible: text !== ""
                text: page.kinds[page.group].use
            }
            Dim { text: "They run on this computer, no picture or sound is sent anywhere. Downloads start only when you click." }
            RowLayout {
                spacing: 6
                Label { text: "Run on:"; color: page.colorText; font.pixelSize: 12 }
                Where {
                    id: forAll
                    objectName: "aiDeviceForAll"
                    Layout.preferredWidth: 330; Layout.fillWidth: true; Layout.minimumWidth: 100; Layout.maximumWidth: 330
                    onChosen: function(d) { device = d }
                }
                PageButton { objectName: "aiDeviceApply"; text: "Apply to All Models"; onClicked: AiModels.setDeviceForAll(AiModels.devices[forAll.currentIndex].id) }
            }
            Dim { objectName: "aiCpuMode"; visible: AiModels.cpuMode; color: "#f0c070"; text: "The program is in CPU mode (top bar): every model runs on the CPU, whatever is chosen here." }

            Column {
                Layout.fillWidth: true
                spacing: 10
                Repeater {
                    id: cards
                    model: page.shown
                    delegate: Rectangle {
                        id: card
                        readonly property var m: modelData
                        readonly property var info: modelData.info
                        readonly property bool busy: m.state === "downloading" || m.state === "checking" || m.state === "converting"
                        property bool open: false
                        objectName: "aiModel_" + m.modelId
                        width: parent.width
                        implicitHeight: cardCol.implicitHeight + 20
                        color: page.colorPanel
                        border.color: page.colorBorder
                        radius: 3

                        // (plain positioners: a Layout loses items that turn visible while it is hidden, Qt 6.4)
                        Column {
                            id: cardCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            spacing: 6

                            RowLayout {
                                width: cardCol.width
                                spacing: 8
                                Label { text: card.info.name; color: page.colorText; font.pixelSize: 13; font.bold: true }
                                Item { Layout.fillWidth: true }
                                Label {
                                    objectName: "aiState_" + card.m.modelId
                                    text: page.stateText(card.m)
                                    color: page.stateColor(card.m)
                                    font.pixelSize: 12
                                }
                            }
                            Dim { width: cardCol.width; text: card.info.summary; color: page.colorText }
                            Flow {
                                width: cardCol.width
                                spacing: 4
                                Label { text: "For: " + card.info.purpose + "  \u00b7  " + card.info.size + "  \u00b7  By"; color: page.colorSubText; font.pixelSize: 11 }
                                Link { text: card.info.author; url: card.info.homepage }
                                Label { text: " \u00b7  Licence:"; color: page.colorSubText; font.pixelSize: 11 }
                                Link { text: card.info.licence; url: card.info.licenceUrl }
                            }

                            Row {
                                spacing: 8
                                Label { anchors.verticalCenter: parent.verticalCenter; text: "Runs on:"; color: page.colorSubText; font.pixelSize: 11 }
                                Where {
                                    objectName: "aiDevice_" + card.m.modelId
                                    visible: card.info.devices.indexOf("gpu") >= 0
                                    width: 330
                                    device: card.m.device
                                    onChosen: function(d) { AiModels.setDevice(card.m.modelId, d) }
                                }
                                Label {
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: card.info.devices.indexOf("gpu") < 0
                                    text: "the CPU"
                                    color: page.colorText; font.pixelSize: 11
                                }
                                Label {
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: card.info.engine === "whisper" && (AiModels.cpuMode || card.m.device === "cpu")
                                    text: "slow on the CPU"
                                    color: "#f0c070"; font.pixelSize: 11
                                }
                            }

                            // the version with 16-bit numbers
                            Column {
                                id: half
                                readonly property var h: card.m.half
                                readonly property string id: card.m.modelId
                                objectName: "aiHalf_" + id
                                visible: h.made !== undefined && card.m.state === "ready"
                                width: cardCol.width
                                spacing: 4
                                Row {
                                    spacing: 8
                                    Label { anchors.verticalCenter: parent.verticalCenter; text: "Version:"; color: page.colorSubText; font.pixelSize: 11 }
                                    ComboBox {
                                        objectName: "aiVersion_" + half.id
                                        visible: !!half.h.made && !!half.h.original
                                        width: 200; implicitHeight: 24; font.pixelSize: 11
                                        model: ["Original (" + half.h.originalSize + ")", "Faster (" + half.h.size + ")"]
                                        currentIndex: half.h.uses === "half" ? 1 : 0
                                        onActivated: function(i) {
                                            AiModels.useHalf(half.id, i === 1)
                                            currentIndex = Qt.binding(function() { return half.h.uses === "half" ? 1 : 0 })
                                        }
                                    }
                                    Label {
                                        objectName: "aiVersionText_" + half.id
                                        visible: !half.h.made || !half.h.original
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: half.h.made ? "Faster (" + half.h.size + ")" : "Original (" + half.h.originalSize + ")"
                                        color: page.colorText; font.pixelSize: 11
                                    }
                                    PageButton { objectName: "aiMakeHalf_" + half.id; visible: !half.h.made; text: "Make Faster Version (" + half.h.size + ")"; onClicked: AiModels.makeHalf(half.id) }
                                    PageButton { objectName: "aiDeleteHalf_" + half.id; visible: !!half.h.made && !!half.h.original; text: "Delete Faster"; onClicked: AiModels.removeHalf(half.id) }
                                    PageButton { objectName: "aiDeleteOriginal_" + half.id; visible: !!half.h.made && !!half.h.original; text: "Delete Original..."; onClicked: { originalQuestion.item = card.m; originalQuestion.open() } }
                                    PageButton { objectName: "aiGetOriginal_" + half.id; visible: !!half.h.made && !half.h.original; text: "Download Original (" + half.h.originalSize + ")"; onClicked: AiModels.downloadOriginal(half.id) }
                                }
                                Dim {
                                    objectName: "aiAdvice_" + half.id
                                    visible: !half.h.made
                                    width: half.width
                                    color: half.h.advised ? "#f0c070" : page.colorSubText
                                    text: "The faster version has 16-bit numbers instead of 32-bit ones: half the memory, hardly any difference in the mask. It is made on this computer in a few seconds. " + (half.h.advice || "")
                                }
                            }

                            // the download
                            RowLayout {
                                width: cardCol.width
                                visible: card.busy
                                spacing: 10
                                ProgressBar {
                                    objectName: "aiProgress_" + card.m.modelId
                                    Layout.fillWidth: true
                                    value: card.m.progress
                                    indeterminate: card.m.state === "checking" && card.m.progress === 0
                                }
                                Label {
                                    text: card.m.state === "downloading" && !card.m.waiting && card.m.progress > 0 ? card.m.progressText : ""
                                    color: page.colorSubText
                                    font.pixelSize: 11
                                }
                            }
                            Label {
                                objectName: "aiError_" + card.m.modelId
                                width: cardCol.width
                                visible: text !== ""
                                wrapMode: Text.Wrap
                                text: card.m.error
                                color: page.colorBad
                                font.pixelSize: 11
                            }
                            Dim { width: cardCol.width; objectName: "aiNote_" + card.m.modelId; visible: text !== ""; text: card.m.note }
                            Label {
                                objectName: "aiTest_" + card.m.modelId
                                width: cardCol.width
                                visible: text !== ""
                                wrapMode: Text.Wrap
                                text: card.m.testText
                                color: card.m.testState === "ok" ? page.colorGood : card.m.testState === "failed" ? page.colorBad : page.colorSubText
                                font.pixelSize: 11
                            }

                            Item {
                                width: cardCol.width
                                height: detailsButton.implicitHeight
                                Row {
                                    id: buttons
                                    spacing: 8
                                    PageButton {
                                        objectName: "aiDownload_" + card.m.modelId
                                        visible: !card.busy && card.m.state !== "ready"
                                        text: card.m.state === "damaged" ? "Download Again..." : card.m.partial ? "Resume..." : "Download..."
                                        onClicked: { downloadQuestion.item = card.m; downloadQuestion.open() }
                                    }
                                    PageButton {
                                        objectName: "aiCancel_" + card.m.modelId
                                        visible: card.busy
                                        text: "Cancel"
                                        onClicked: AiModels.cancel(card.m.modelId)
                                    }
                                    PageButton {
                                        objectName: "aiTestButton_" + card.m.modelId
                                        visible: card.m.state === "ready"
                                        enabled: card.m.testState !== "running"
                                        text: "Test"
                                        // (below: above it would cover the result)
                                        ToolTip {
                                            y: parent.height + 4
                                            visible: parent.hovered
                                            delay: 600
                                            text: card.info.engine === "voice" ? "Cleans a second of noise" : card.info.engine === "whisper" || card.info.engine === "tinyasr" ? "Loads the model and runs it on a second of silence" : "Runs the model twice on a made-up grey picture"
                                        }
                                        onClicked: card.info.engine === "voice" ? CleanVoice.test(card.m.modelId) : card.info.engine === "whisper" || card.info.engine === "tinyasr" ? Speech.test(card.m.modelId) : AiWorker.test(card.m.modelId)
                                    }
                                    PageButton {
                                        objectName: "aiDelete_" + card.m.modelId
                                        visible: !card.busy && (card.m.state === "ready" || card.m.state === "damaged" || card.m.partial)
                                        text: "Delete..."
                                        onClicked: { deleteQuestion.item = card.m; deleteQuestion.open() }
                                    }
                                }
                                // The credit some licences want where the model is used.
                                Label {
                                    anchors.left: buttons.right
                                    anchors.right: detailsButton.left
                                    anchors.margins: 8
                                    anchors.verticalCenter: parent.verticalCenter
                                    horizontalAlignment: Text.AlignRight
                                    elide: Text.ElideRight
                                    text: card.info.attribution
                                    color: page.colorText
                                    font.pixelSize: 11
                                }
                                PageButton {
                                    id: detailsButton
                                    objectName: "aiDetails_" + card.m.modelId
                                    anchors.right: parent.right
                                    flat: true
                                    text: card.open ? "Less" : "Details"
                                    onClicked: card.open = !card.open
                                }
                            }

                            GridLayout {
                                width: cardCol.width
                                visible: card.open
                                columns: 2
                                columnSpacing: 12
                                rowSpacing: 4
                                component Key: Label { color: page.colorSubText; font.pixelSize: 11; Layout.alignment: Qt.AlignTop }
                                component Value: Label { Layout.fillWidth: true; color: page.colorText; font.pixelSize: 11; wrapMode: Text.Wrap }
                                Key { text: "Version" }
                                Value { text: card.info.version }
                                Key { text: "Training data" }
                                Value { text: card.info.trainingData }
                                Key { text: "Credit"; visible: card.info.attribution !== "" }
                                Value { text: "\"" + card.info.attribution + "\" is shown wherever the model is used."; visible: card.info.attribution !== "" }
                                Key { text: "Files" }
                                Value { text: card.info.files.map(function(f) { return f.name + " (" + f.size + ")" }).join("\n") }
                                Key { text: "Folder" }
                                Value { text: card.info.folder; font.family: "Monospace" }
                                Key { text: "" }
                                PageButton {
                                    objectName: "aiCheck_" + card.m.modelId
                                    enabled: card.m.state === "ready" || card.m.state === "damaged"
                                    text: "Check Files"
                                    ToolTip.visible: hovered
                                    ToolTip.delay: 600
                                    ToolTip.text: "Compares the files with their SHA-256 checksums"
                                    onClicked: AiModels.check(card.m.modelId)
                                }
                            }
                        }
                    }
                }
            }

            // one model for each language
            Rectangle {
                id: more
                objectName: "aiMoreLanguages"
                visible: page.languages.length > 0 && page.kinds[page.group].tasks.indexOf("speech") >= 0
                Layout.fillWidth: true
                implicitHeight: moreCol.implicitHeight + 20
                color: page.colorPanel
                border.color: page.colorBorder
                radius: 3
                readonly property var picked: page.languages[moreLanguage.currentIndex] || null
                Column {
                    id: moreCol
                    anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
                    spacing: 6
                    Label { text: "BuzzASR: one speech model for each language"; color: page.colorText; font.pixelSize: 13; font.bold: true }
                    Dim { width: moreCol.width; text: "Whisper large v3 trained further for a single language, 3.1 GB each. Often without capital letters and punctuation." }
                    Row {
                        spacing: 8
                        ComboBox {
                            id: moreLanguage
                            objectName: "aiMoreLanguage"
                            width: 200; implicitHeight: 24; font.pixelSize: 11
                            popup.height: 300
                            model: page.languages.map(function(m) { return m.info.languageName })
                            Component.onCompleted: {
                                var own = Qt.locale().name.split("_")[0]
                                currentIndex = Math.max(0, page.languages.findIndex(function(m) { return m.info.language === own }))
                            }
                        }
                        PageButton {
                            objectName: "aiMoreDownload"
                            readonly property bool here: !!more.picked && ["ready", "downloading", "checking"].indexOf(more.picked.state) >= 0
                            enabled: !!more.picked
                            text: here ? "Show" : more.picked && more.picked.partial ? "Resume..." : "Download..."
                            // its card, where the progress is, comes above this box
                            onClicked: {
                                if (here) { page.show(more.picked.modelId); return }
                                downloadQuestion.item = more.picked
                                downloadQuestion.open()
                            }
                        }
                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            text: more.picked && more.picked.state !== "absent" ? page.stateText(more.picked) : ""
                            color: more.picked ? page.stateColor(more.picked) : page.colorSubText
                            font.pixelSize: 11
                        }
                    }
                    Dim {
                        width: moreCol.width
                        objectName: "aiMoreErrors"
                        visible: !!more.picked
                        color: more.picked && more.picked.info.errors >= more.picked.info.errorsPlain ? "#f0c070" : page.colorSubText
                        text: more.picked ? "Wrong letters, as its makers measured: " + more.picked.info.errors + " %, plain Whisper large v3 " + more.picked.info.errorsPlain + " %."
                                            + (more.picked.info.errors >= more.picked.info.errorsPlain ? " For this language plain Whisper is the better choice." : "") : ""
                    }
                    CheckBox {
                        id: narrowBox
                        objectName: "aiNarrow"
                        text: "Always load with 8-bit numbers: half the video memory, faster, hardly less accurate"      // (without a text the style puts the box in the middle)
                        width: moreCol.width
                        padding: 0
                        implicitHeight: 24
                        checked: AiModels.narrow
                        onToggled: AiModels.narrow = checked
                        contentItem: Label {
                            leftPadding: narrowBox.indicator.width + narrowBox.spacing
                            text: narrowBox.text
                            color: page.colorText; font.pixelSize: 11; verticalAlignment: Text.AlignVCenter
                        }
                    }
                    Dim { width: moreCol.width; text: "Otherwise that is done only when the GPU has too little free memory for the whole model (4.8 GB)." }
                }
            }

            // small ones, each for a few languages
            Rectangle {
                id: tiny
                objectName: "aiTinyLanguages"
                visible: tiny.languages.length > 0 && page.kinds[page.group].tasks.indexOf("speech") >= 0
                Layout.fillWidth: true
                implicitHeight: tinyCol.implicitHeight + 20
                color: page.colorPanel
                border.color: page.colorBorder
                radius: 3
                readonly property var languages: root.transcripts ? root.transcripts.languagesOf("tinyasr") : []
                readonly property var picked: languages.length > 0 && tinyLanguage.currentIndex >= 0 ? root.transcripts.packFor("tinyasr", languages[tinyLanguage.currentIndex].code) : null
                Column {
                    id: tinyCol
                    anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
                    spacing: 6
                    Label { text: "TinyASR: small, quick packs, each for one to four languages"; color: page.colorText; font.pixelSize: 13; font.bold: true }
                    Dim { width: tinyCol.width; text: "Runs on the processor alone, many times faster than real time, with any graphics card or none. Less accurate than the large Whisper, above all with noise, music or several voices." }
                    Row {
                        spacing: 8
                        ComboBox {
                            id: tinyLanguage
                            objectName: "aiTinyLanguage"
                            width: 200; implicitHeight: 24; font.pixelSize: 11
                            popup.height: 300
                            model: tiny.languages.map(function(l) { return l.name })
                            Component.onCompleted: {
                                var own = Qt.locale().name.split("_")[0], at = function(c) { return tiny.languages.findIndex(function(l) { return l.code === c }) }
                                currentIndex = at(own) >= 0 ? at(own) : Math.max(0, at("en"))
                            }
                        }
                        PageButton {
                            objectName: "aiTinyDownload"
                            readonly property bool here: !!tiny.picked && ["ready", "downloading", "checking"].indexOf(tiny.picked.state) >= 0
                            enabled: !!tiny.picked
                            text: here ? "Show" : tiny.picked && tiny.picked.partial ? "Resume..." : "Download..."
                            onClicked: {
                                if (here) { page.show(tiny.picked.modelId); return }
                                downloadQuestion.item = tiny.picked
                                downloadQuestion.open()
                            }
                        }
                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            text: tiny.picked && tiny.picked.state !== "absent" ? page.stateText(tiny.picked) : ""
                            color: tiny.picked ? page.stateColor(tiny.picked) : page.colorSubText
                            font.pixelSize: 11
                        }
                    }
                    Dim { width: tinyCol.width; objectName: "aiTinyPack"; text: tiny.picked ? "The pack is for: " + tiny.picked.info.languageName + "." : "" }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Label { objectName: "aiUsed"; text: "Disk space used: " + AiModels.usedText; color: page.colorSubText; font.pixelSize: 11 }
                Item { Layout.fillWidth: true }
                PageButton {
                    objectName: "aiOpenFolder"
                    text: "Open Folder"
                    enabled: AiModels.usedBytes > 0
                    onClicked: Qt.openUrlExternally("file://" + AiModels.folder)
                }
            }
        }
    }
}
