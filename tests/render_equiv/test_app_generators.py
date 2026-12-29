#!/usr/bin/env python3
"""The Generators tab of the Project Bin (Editing) and the Title tab of the right panel.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, P, R, T, all_clips, check, clear_notice, clip, idle, notice, seek, undo_count, undo_label, wait_until, call, load  # noqa: E402
from test_app_clip_monitor import drag, find, rect, settle, click, snap  # noqa: E402

W = "editingWorkspaceLoader.item"
c = T.clip
#            V1: a 0..4 (all of the file), b 12..14; V2: k 10..14
CLIPS = [c("a", "V1", "bars.mp4", 0.0, 8.0), c("b", "V1", "bars.mp4", 12.0, 2.0), c("k", "V2", "full.mp4", 10.0, 5.0)]


def main():
    from clip_common import connect
    api = connect()
    load(api, "gen", CLIPS)
    api.exec(f"{P}.pixelsPerSecond = 30; Backend.setSetting('editing/rightTab', 0); return true;"); settle()
    tracks = lambda: api.eval(f"{P}.tracksArray().map(function(t){{return t.trackId}})")  # noqa: E731
    was = tracks()

    def spot(track, t):
        """the middle of a track at second t, on the screen"""
        x, y, _, _, _ = rect(api, P, "timelineDropArea")
        o = find(api, P, "timelineDropArea", f"[o.headerWidth - o.flickable.contentX + {t} * {P}.pixelsPerSecond, {P}.getTrackYPosition('{track}') + 20]")
        return x + o[0], y + o[1]

    def drop(track, t, hold=None):
        x, y, w, h, vis = rect(api, W, "generator_title")
        assert vis
        clear_notice(api)
        before = {k["clipId"] for k in all_clips(api)}
        drag(api, x + 60, y + h / 2, *spot(track, t), hold=hold)
        idle(api)
        return [k for k in all_clips(api) if k["clipId"] not in before]

    tab = lambda: find(api, W, "rightTabs", "o.currentIndex")  # noqa: E731
    names = lambda bin_: find(api, "root.contentItem", bin_, "(function(){var l=[]; for(var i=0;i<o.count;i++) l.push(o.itemAt(i).text); return l})()")  # noqa: E731
    check("the tabs: Generators only beside a timeline", names("binTabs") == ["Files", "Virtual", "Timelines", "Generators"] and names("loggingBinTabs") == ["Files", "Virtual", "Timelines"],
          {"editing": names("binTabs"), "logging": names("loggingBinTabs")})
    x, y, w, h, _ = rect(api, W, "binTabGenerators")
    click(api, x + w / 2, y + h / 2)
    check("Title is there", find(api, W, "generator_title", "o.visible") is True, {})
    snap("generators.png")

    n0 = undo_count(api)
    new = drop("V2", 1.0)
    check("an empty place of a track: the title is there", len(new) == 1 and new[0]["trackId"] == "V2" and new[0]["clipKind"] == "title" and abs(new[0]["startTime"] - 1.0) < 0.15, {"new": new})
    check("one undo step, selected, its settings are up", undo_count(api) == n0 + 1 and undo_label(api) == "Add clip" and api.eval(f"{P}.selectedClipId") == new[0]["clipId"]
          and tab() == 2 and find(api, W, "titlePanel", "o.visible && o.clipMode && o.width > 100") is True, {"tab": tab(), "label": undo_label(api)})
    snap("generators_title_tab.png")
    item = api.eval(f"Backend.projectBinModel.sectionOf({new[0]['sourceItemId']!r})")
    check("its item is in Virtual, as before", item == "virtual", {"section": item})
    api.exec(f"{P}.selectOnly('a'); return true;"); settle()
    check("another clip selected: the tab from before is back", tab() == 0, {"tab": tab()})
    call(api, "undo()"); idle(api)

    new = drop("V1", 2.0, hold=lambda: snap("generators_above.png"))
    check("onto a clip: on the free track above it, at that place", len(new) == 1 and new[0]["trackId"] == "V2" and abs(new[0]["startTime"] - 2.0) < 0.15 and undo_count(api) == n0 + 1, {"new": new, "notice": notice(api)})
    check("the clip under it is as it was", [clip(api, "a")[k] for k in ("trackId", "startTime", "durationSeconds")] == ["V1", 0, 4], {})
    call(api, "undo()"); idle(api)

    new = drop("V1", 13.0)
    check("onto a clip with a clip above it: nothing, and it says why", new == [] and "Add a video track" in notice(api), {"new": new, "notice": notice(api)})
    snap("generators_no_room.png")
    api.exec(f"{P}.setTrackLocked('V2', true); return true;"); settle()
    new = drop("V1", 2.0)
    check("the track above is locked: the same", new == [] and "Add a video track" in notice(api), {"new": new, "notice": notice(api)})
    api.exec(f"{P}.setTrackLocked('V2', false); return true;"); settle()
    check("no track was made", tracks() == was, {"tracks": tracks()})

    # a saved title of the Virtual tab opens its settings there, too
    call(api, "undo()") if undo_count(api) > n0 else None
    tid = api.eval("Backend.projectBinModel.addTitleItem('Mine', Backend.defaultTitleParams('Mine'))")
    api.exec(f"{W}.revealInBin('{tid}'); return true;"); settle()
    check("a saved title is found in Virtual", find(api, W, "binTabs", "o.section") == "virtual", {})
    api.exec(f"{P}.clearSelection ? {P}.clearSelection() : {P}.selectOnly(''); {W}.showTitlePanel(); return true;"); settle()
    check("its settings in the same tab", tab() == 2 and find(api, W, "titlePanel", "o.binMode") is True, {"tab": tab()})

    cats = api.eval("(function(){" + "function F(o){if(!o)return null; if(o.categories&&o.applyPreset)return o; var c=o.children||[]; for(var i=0;i<c.length;i++){var r=F(c[i]); if(r)return r} return null}"
                    + f" return F({W}).categories.map(function(k){{return k.name}})}})()")
    check("the Effects list has effects only", cats == ["Video Effects", "Audio Effects"], {"categories": cats})
    api.exec(f"{P}.selectOnly('k'); Backend.selectedProjectBinItemId = ''; root.currentWorkspace = 'Effects'; return true;"); settle()
    plain = find(api, W, "titlePanel", "o.parent.visible")
    api.exec(f"Backend.selectedProjectBinItemId = '{tid}'; return true;"); settle()
    check("Effects: the panel is there only for a title", plain is False and find(api, W, "titlePanel", "o.visible && o.width > 100") is True, {"plain": plain})
    snap("generators_effects.png")
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()
    check("back in Editing: in its tab again", find(api, W, "titlePanel", "o.visible") is True, {"tab": tab()})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
