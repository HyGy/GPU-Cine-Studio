#!/usr/bin/env python3
"""Track lock: nothing on a locked track can be edited.

  1  the padlock locks a track and the tracks linked to it, one undo step
  2  every writer refuses with "Track X is locked." and leaves the timeline byte-identical;
     the AI tools answer track_locked
  3  operations over several clips skip locked tracks; mute / volume / name still work
  4  saved and loaded again

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import *  # noqa: F401,F403
import clip_common as C


def locked_tracks(api):
    return api.eval(f"{P}.tracksArray().filter(function(t){{return t.locked}}).map(function(t){{return t.trackId}})")


def check_lock(api):
    n = undo_count(api)
    before = state(api)
    pos = api.eval("(function(){function F(o){if(!o)return null;if(o.objectName==='trackLock_V1')return o;"
                   "var c=o.children||[];for(var i=0;i<c.length;i++){var r=F(c[i]);if(r)return r}return null}"
                   "var it=F(root.contentItem); var p=it.mapToGlobal(it.width/2,it.height/2); return [p.x,p.y]})()")
    xdo("mousemove", "--sync", int(pos[0]), int(pos[1]))
    xdo("click", 1)
    wait_until(lambda: locked_tracks(api) != [], 10, "padlock click")
    idle(api)
    check("padlock click locks V1 and the track linked to it", locked_tracks(api) == ["V1", "A1"]
          and undo_count(api) == n + 1 and undo_label(api) == "Lock track V1",
          {"locked": locked_tracks(api), "label": undo_label(api)})
    call(api, "undo()")
    idle(api)
    check("undo unlocks both, byte-identical", state(api) == before, {})
    call(api, "redo()")
    check("redo locks again", locked_tracks(api) == ["V1", "A1"], {})
    call(api, "setTrackLocked('A1', false)")
    check("unlocking the audio half unlocks the video track too", locked_tracks(api) == []
          and undo_label(api) == "Unlock track A1", {"l": locked_tracks(api), "label": undo_label(api)})
    call(api, "setTrackLocked('V1', true)")


def check_writers(api):
    """Every writer of TimelinePanel on a locked clip / track."""
    preset = J({"type": "brightness", "name": "Brightness", "mediaType": "video", "params": {"brightness": 0.2}})
    place = lambda v, a: (f"placeBinClip({{sourceItemId:'item_pic_a.mp4', itemName:'x', itemPath:'', videoTrackId:{J(v)},"
                          f" audioTrackId:{J(a)}, startTime: 12, durationSeconds: 2, logKind:'drop'}})")
    seek(api, 8.5)
    api.exec(f"{P}.setActiveTrack('V1'); return true;")
    ops = {
        "transition type": "setTransitionTypeById('a1', 'bar-wipe-lr')",
        "transition softness": "setTransitionParamsById('a1', 100, true)",
        "transition duration": "setTransitionDurationById('a1', 0.4)",
        "transition remove": "removeTransitionById('a1')",
        "transition add": f"applyTransitionById('a2')",
        "link": "linkClips('a1', 'a2')",
        "unlink": "unlinkClips('c3')",
        "delete track": "deleteTracks(['V1','A1'], 'V1')",
        "grade": "setClipGrade('c3', null)",
        "grades": "setClipsGrade(['c3','a1'], null)",
        "effects": "setClipEffects('a1', [], true)",
        "write effects": f"writeClipEffects('a1', [{preset}], 'x')",
        "effect on/off": "setClipEffectEnabled('c3', 'x', false)",
        "effect params": "setClipEffectParams('c3', 'x', {a: 1})",
        "effect remove": "removeClipEffect('c3', 'x')",
        "preset": f"applyPresetToClips({preset}, ['a1','a2'])",
        "title text": "setClipTitleParams('a1', {text:'no'}, true)",
        "add title": "addTitleClip('V1', 15, 'x')",
        "bin drop": place("V1", "A2"),
        "bin drop, linked audio on a locked track": place("V2", "A1"),
        "delete": "deleteClipsById(['a1','c3'], true)",
        "delete the audio half": "deleteClipById('c4', true)",
        "split (active track)": "splitAtPlayhead()",
        "trim start": "trimStartToPlayhead()",
        "trim end": "trimEndToPlayhead()",
    }
    seek(api, 8.5)
    for name, expr in ops.items():
        before, n = state(api), undo_count(api)
        clear_notice(api)
        call(api, expr)
        said = notice(api)
        check(f"locked: {name} refused", state(api) == before and undo_count(api) == n
              and said.startswith("Track ") and said.endswith(" is locked."),
              {"notice": said, "changed": state(api) != before, "steps": undo_count(api) - n})


def check_tools(api):
    fx = {"type": "brightness", "params": {"brightness": 0.2}}
    calls = {
        "set_clip_effects": {"clipId": "a1", "effects": [dict(fx, id="f1")]},
        "set_clip_grade": {"clipId": "c3", "grade": None},
        "add_effect": {"clipIds": ["a1"], "effect": fx},
        "delete_clips": {"clipIds": ["a1"]},
        "split_clips": {"clipIds": ["a2"], "at_s": 5.0},
        "trim_to_playhead": {"side": "start"},
        "delete_tracks": {"trackIds": ["V1"]},
        "add_clip": {"binItemId": "item_pic.mp4", "trackId": "V1", "start_s": 14.0},
    }
    before, n = state(api), undo_count(api)
    got = {}
    for name, args in calls.items():
        r = api.tool(name, args)
        got[name] = r.get("error", {}).get("code") or r
    check("AI edit tools answer track_locked, nothing changes",
          all(v == "track_locked" for v in got.values()) and state(api) == before and undo_count(api) == n, got)


def check_skips(api):
    n = undo_count(api)
    before = layout(api)
    seek(api, 8.5)
    api.exec(f"{P}.splitAllTracksMode = true; return true;")
    call(api, "splitAtPlayhead()")
    now = layout(api)
    check("Split All cuts the unlocked track only", len(now) == len(before) + 1
          and all(now.get(k) == before[k] for k in ("c3", "c4", "a1", "a2")) and "k1" not in now,
          {"new": [v for k, v in now.items() if k not in before]})
    undo_all(api, n)
    api.exec(f"{P}.splitAllTracksMode = false; {P}.rippleEditEnabled = true; {P}.rippleAllTracks = true; return true;")
    call(api, "deleteClipsById(['t1'], true)")
    now = layout(api)
    check("all-tracks ripple moves unlocked tracks only", "t1" not in now and now["c3"] == before["c3"]
          and now["c4"] == before["c4"] and now["k1"][1] == round(before["k1"][1] - 7.0, 3), now)
    undo_all(api, n)
    api.exec(f"{P}.rippleAllTracks = false; {P}.rippleEditEnabled = false; return true;")
    call(api, "deleteClipsById(['a1', 't1'], true)")
    now = layout(api)
    check("multi-delete removes the unlocked clip only", "t1" not in now and "a1" in now, now)
    undo_all(api, n)
    call(api, f"applyPresetToClips({J({'type': 'brightness', 'name': 'B', 'params': {}})}, ['a1','k1'])")
    check("multi-clip effect skips the locked clip", len(api.eval(f"{P}.clipEffects('a1')")) == 0
          and len(api.eval(f"{P}.clipEffects('k1')")) == 2, {})
    undo_all(api, n)

    r = api.tool("set_track", {"trackId": "A1", "volume": 0.5})
    call(api, "setTrackHidden(1, true)")
    call(api, "setTrackMuted(2, true)")
    check("volume, hide and mute still work on locked tracks",
          r.get("ok") and api.eval(f"[{P}.tracksModel.get(2).volume, {P}.tracksModel.get(1).hidden, {P}.tracksModel.get(2).muted]")
          == [0.5, True, True], r)
    undo_all(api, n)


def check_ui(api):
    api.exec(f"{P}.setTrackHeight(50); return true;")     # all four rows in the window
    settle()
    before = state(api)
    a = clip_point(api, "a2")
    clear_notice(api)
    drag(a, [a[0] + 220, a[1]])
    check("a locked clip cannot be dragged", state(api) == before and notice(api) == "Track V1 is locked.",
          {"notice": notice(api)})
    check("it can still be selected", api.eval(f"{P}.selectedClipId") == "a2", {})
    k = clip_point(api, "k1")
    target = clip_point(api, "c3", 0.9)
    clear_notice(api)
    drag(k, [k[0] + 40, target[1]])
    check("an unlocked clip cannot be dragged onto a locked track", state(api) == before, {"k1": layout(api).get("k1")})
    api.exec(f"{P}.selectOnly('a2'); {P}.setActiveTrack('V1'); return true;")
    settle()
    m = api.eval("(function(){var o={};for(var i=0;i<editMenu.count;i++){var it=editMenu.itemAt(i);if(it.objectName)o[it.objectName]=it.enabled}return o})()")
    check("Edit menu: delete and split off on a locked clip / track", not m["menuDeleteClip"] and not m["menuSplit"], m)
    api.exec("root.currentWorkspace = 'Effects'; return true;")
    settle()
    snap("lock_effects.png")
    api.exec("root.currentWorkspace = 'Editing'; return true;")
    idle(api)
    snap("lock_timeline.png")


def main():
    api = C.connect()
    path = load(api, "lock")
    check_lock(api)
    check_writers(api)
    check_tools(api)
    check_skips(api)
    check_ui(api)

    api.exec("root.saveProject(); return true;")
    wait_until(lambda: '"locked": true' in open(path).read() or '"locked":true' in open(path).read(), 30, "saved")
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval(f"!loadingDialog.visible && {P}.clipsModel.count > 0") is True, 90, "reload")
    idle(api)
    check("locked tracks are saved and loaded", locked_tracks(api) == ["V1", "A1"], {"l": locked_tracks(api)})
    return finish()


if __name__ == "__main__":
    sys.exit(main())
