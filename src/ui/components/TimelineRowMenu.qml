import QtQuick
import QtQuick.Controls

// Right click on a row of the bin's Timelines tab, in both workspaces.
// clipRef: the row's {timelineId, | linked, problem, newer: of another project}.
Menu {
    id: menu
    property var clipRef: ({})
    property var workspace: null            // EditingWorkspace
    readonly property string timelineId: (clipRef && clipRef.timelineId) || ""
    readonly property bool link: !!clipRef && clipRef.linked !== undefined
    signal playRequested(string timelineId)
    signal notice(string text)

    component Entry: MenuItem { height: visible ? implicitHeight : 0 }

    Entry {
        objectName: "timelineRowPlay"
        text: "Play in Clip Monitor"
        enabled: !menu.link || menu.clipRef.problem === ""
        onTriggered: menu.playRequested(menu.timelineId)
    }
    Entry {
        text: "Open Timeline"
        visible: !menu.link
        onTriggered: menu.workspace.editTimeline(menu.timelineId)
    }
    Entry {
        text: "Load New Version"
        visible: menu.link
        enabled: menu.link && menu.clipRef.newer === true
        onTriggered: menu.workspace.loadLink(menu.timelineId)
    }
    Entry {
        text: "Locate Project..."
        visible: menu.link
        onTriggered: menu.workspace.locateLink(menu.timelineId)
    }
    Entry {
        text: "Remove Link"
        visible: menu.link
        onTriggered: { var why = menu.workspace.removeLink(menu.timelineId); if (why !== "") menu.notice(why) }
    }
}
