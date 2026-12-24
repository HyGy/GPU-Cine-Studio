#!/usr/bin/env python3
"""Cut / Copy / Paste of clips and Paste Attributes.

  1  copy takes the linked partner; paste at the playhead: new ids, one undo step, selected, playhead after
  2  tracks: the primary clip goes to the active track, the others keep their distance; a missing track refuses
  3  a transition is kept with both clips, else the clip gets its cut range
  4  cut: ripple decides about the gap; refused delete = nothing cut; locked
  5  refusals leave the timeline byte-identical
  6  another timeline with another size; a new project empties the clipboard
  7  Ctrl+X / C / V, rebinding shown in the menu, text fields keep the keys
  8  Paste Attributes
  9  clicks: clips or a transition are selected, never both; empty space deselects

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import *  # noqa: F401,F403
import clip_common as C

CB = f"{P}.clipboard"


# a far clip, so that the playhead can stand behind the others
FIX = C.clips() + [C.T.clip("far", "A2", "pic_a.mp4", 30.0, 1.0, vid=False, hasA=True)]


def check_append(api):
    """The playhead stops a frame short of the end: pasting there appends."""
    load(api, "append")
    select(api, "c3")
    run(api, "copy")
    active(api, "V2")            # k1 on V2 ends the timeline
    old = ids_of(api)
    api.exec('root.runAction("go_end"); return true;')
    idle(api)
    run(api, "paste")
    first = new_clips(api, old)
    old = ids_of(api)
    run(api, "paste")
    second = new_clips(api, old)
    check("paste at the end of the timeline appends, and again",
          sorted({round(c["startTime"], 3) for c in first}) == [11.0] and sorted({round(c["startTime"], 3) for c in second}) == [14.0],
          {"first": first, "second": second, "notice": notice(api)})


def select(api, *ids):
    api.exec(f"{P}.selectOnly({J(ids[0])}); " + "".join(f"{P}.toggleSelection({J(i)}); " for i in ids[1:]) + "return true;")


def active(api, tid):
    api.exec(f"{P}.setActiveTrack({J(tid)}); return true;")


def content(api):
    t = api.eval(f"{CB}.json")
    return json.loads(t) if t else None


def run(api, verb):
    api.exec(f"{CB}.run({J(verb)}); return true;")
    idle(api)


def new_clips(api, before_ids):
    return sorted((c for c in all_clips(api) if c["clipId"] not in before_ids),
                  key=lambda c: (c["startTime"], c["trackId"]))


def ids_of(api):
    return {c["clipId"] for c in all_clips(api)}


def spot(c):
    return [c["trackId"], round(c["startTime"], 3), round(c["durationSeconds"], 3), round(c["sourceOffset"], 3)]


def check_basic(api):
    base, n = state(api), undo_count(api)
    select(api, "c3")
    run(api, "copy")
    d = content(api)
    check("copy takes the linked partner and leaves the timeline alone", state(api) == base and undo_count(api) == n
          and [c["clipId"] for c in d["clips"]] == ["c3", "c4"], {"ids": [c["clipId"] for c in d["clips"]]})
    seek(api, 12.0)
    active(api, "V1")
    old = ids_of(api)
    run(api, "paste")
    new = new_clips(api, old)
    pair = len(new) == 2 and new[0]["linkedClipId"] == new[1]["clipId"] and new[1]["linkedClipId"] == new[0]["clipId"]
    check("paste at the playhead: a new linked pair with the grade",
          pair and sorted(map(spot, new)) == [["A1", 12.0, 3.0, 0.0], ["V1", 12.0, 3.0, 0.0]]
          and new[1]["linkGroupId"] != "g1" and any(c["effects"] == clip(api, "c3")["effects"] != "" for c in new),
          {"new": new})
    sel = api.eval(f"{P}.selectedClipIds")
    check("one undo step, the pasted clips selected, the playhead after them",
          undo_count(api) == n + 1 and undo_label(api) == "Paste clip" and sorted(sel) == sorted(c["clipId"] for c in new)
          and abs(api.eval(f"{E}.position") - 14960) <= 45,
          {"label": undo_label(api), "sel": sel, "pos": api.eval(f"{E}.position")})
    check("the engine holds the pasted clips", api.eval(f"{E}.gesLayoutDebug().filter(function(m){{return m.startNs===12000000000}}).length") == 2, {})
    call(api, "undo()")
    idle(api)
    check("undo gives the exact old state", state(api) == base, {})


def refused(api, what, verb, want):
    before, n, board = state(api), undo_count(api), api.eval(f"{CB}.json")
    clear_notice(api)
    run(api, verb)
    said = notice(api)
    check(what, state(api) == before and undo_count(api) == n and want in said and api.eval(f"{CB}.json") == board,
          {"notice": said, "steps": undo_count(api) - n})


def check_refusals(api):
    select(api, "c3")
    run(api, "copy")
    active(api, "V1")
    seek(api, 8.0)
    refused(api, "paste inside a clip: split first", "paste", "split the clip first (S)")
    seek(api, 6.0)
    refused(api, "paste into a gap too short: no overwrite", "paste", "turn on Push")
    select(api, "a1", "k1")
    api.exec(f"{P}.selectedClipId = 'k1'; return true;")
    run(api, "copy")
    seek(api, 14.0)
    refused(api, "a needed track that does not exist is named", "paste", "track V0 does not exist")


def check_tracks(api):
    n = undo_count(api)
    select(api, "c3")
    run(api, "copy")
    seek(api, 14.0)
    for tid, want in (("V2", [["A2", 14.0, 3.0, 0.0], ["V2", 14.0, 3.0, 0.0]]),
                      ("A2", [["A2", 14.0, 3.0, 0.0], ["V2", 14.0, 3.0, 0.0]])):
        old = ids_of(api)
        active(api, tid)
        seek(api, 14.0)
        run(api, "paste")
        got = sorted(map(spot, new_clips(api, old)))
        check("active track " + tid + ": video to V2, its audio by the same distance", got == want, {"got": got})
        undo_all(api, n)


def check_transition(api):
    n = undo_count(api)
    select(api, "a1", "a2")
    api.exec(f"{P}.selectedClipId = 'a1'; return true;")
    run(api, "copy")
    seek(api, 12.0)
    active(api, "V1")
    old = ids_of(api)
    run(api, "paste")
    new = new_clips(api, old)
    check("both clips of a transition: kept", len(new) == 2 and new[0]["hasTransition"]
          and new[0]["transitionOriginalBId"] == new[1]["clipId"] and [spot(c)[1:3] for c in new] == [[12.0, 4.0], [15.0, 3.0]]
          and undo_label(api) == "Paste 2 clips", {"new": new, "label": undo_label(api)})
    undo_all(api, n)
    got = {}
    for cid in ("a1", "a2"):
        select(api, cid)
        run(api, "copy")
        r = content(api)["clips"][0]
        got[cid] = [r["hasTransition"], round(r["durationSeconds"], 3), round(r["sourceOffset"], 3)]
    check("one clip of a transition: whole, in and out points as they are", got == {"a1": [False, 4.0, 0.0], "a2": [False, 3.0, 0.5]}, got)


def check_title_effect(api):
    n = undo_count(api)
    for cid in ("t1", "k1"):
        select(api, cid)
        run(api, "copy")
        seek(api, 15.0)
        active(api, "V2")
        old = ids_of(api)
        run(api, "paste")
        new = new_clips(api, old)
        src = clip(api, cid)
        check(cid + ": title text / keyframed effect come along", len(new) == 1
              and all(new[0][k] == src[k] for k in ("effects", "titleParams", "clipKind", "itemName", "durationSeconds")),
              {"new": new})
        undo_all(api, n)


def check_cut(api):
    base, n = state(api), undo_count(api)
    select(api, "c3")
    run(api, "cut")
    check("cut removes the pair and fills the clipboard", not ids_of(api) & {"c3", "c4"} and undo_count(api) == n + 1
          and undo_label(api) == "Cut clip" and len(content(api)["clips"]) == 2, {"label": undo_label(api)})
    call(api, "undo()")
    idle(api)
    check("undo of the cut gives the exact old state", state(api) == base, {})

    api.exec(f"{P}.rippleEditEnabled = true; {P}.rippleAllTracks = false; return true;")
    select(api, "a1")
    run(api, "cut")
    check("cut with ripple closes the gap", layout(api)["a2"][1] < 3.0 and layout(api)["c3"][1] < 7.0, layout(api))
    undo_all(api, n)
    api.exec(f"{P}.rippleAllTracks = true; return true;")
    run(api, "copy")
    select(api, "t1")
    refused(api, "cut refused by the delete path: nothing is cut, the clipboard stays", "cut", "blocked")
    api.exec(f"{P}.rippleEditEnabled = false; {P}.rippleAllTracks = false; return true;")

    call(api, "setTrackLocked('V1', true)")
    select(api, "c3")
    before = state(api)
    api.exec(f"{CB}.cut(); return true;")
    check("cut on a locked track refused", state(api) == before and notice(api) == "Track V1 is locked.", {"notice": notice(api)})
    run(api, "copy")
    seek(api, 14.0)
    active(api, "V1")
    refused(api, "paste onto a locked track refused", "paste", "is locked.")
    active(api, "V2")
    old = ids_of(api)
    run(api, "paste")
    check("copied from a locked track, pasted onto free ones", len(new_clips(api, old)) == 2, {})
    undo_all(api, n)


def check_menu_and_keys(api):
    idle(api)
    m = "(function(){var o={};for(var i=0;i<editMenu.count;i++){var it=editMenu.itemAt(i);if(it.objectName)o[it.objectName]=[it.enabled,it.text]}return o})()"
    api.exec(f"{CB}.clear(); {P}.selectOnly(''); return true;")
    got = api.eval(m)
    check("nothing selected, empty clipboard: all off", not any(got[k][0] for k in ("menuCut", "menuCopy", "menuPaste", "menuPasteAttributes"))
          and api.eval("[cutBtn.enabled, copyBtn.enabled, pasteBtn.enabled]") == [False] * 3, got)
    check("keys shown", got["menuCut"][1].endswith("\tCtrl+X") and got["menuCopy"][1].endswith("\tCtrl+C")
          and got["menuPaste"][1].endswith("\tCtrl+V") and got["menuPasteAttributes"][1].endswith("\tCtrl+Shift+V"), got)
    n = undo_count(api)
    api.exec("root.requestActivate(); return true;")
    select(api, "c3")
    active(api, "V1")
    seek(api, 12.0)
    xdo("key", "ctrl+c")
    wait_until(lambda: api.eval(f"{CB}.hasClips") is True, 10, "Ctrl+C")
    xdo("key", "ctrl+v")
    wait_until(lambda: api.eval(f"{P}.clipsModel.count") == 10, 10, "Ctrl+V")
    idle(api)
    xdo("key", "ctrl+x")
    wait_until(lambda: api.eval(f"{P}.clipsModel.count") == 8, 10, "Ctrl+X")
    check("Ctrl+C / Ctrl+V / Ctrl+X", undo_label(api) == "Cut clip" and undo_count(api) == n + 2, {"label": undo_label(api)})
    undo_all(api, n)
    api.exec("Backend.shortcuts.setSequences('paste', ['Ctrl+K']); return true;")
    check("a rebound key is shown", api.eval(m)["menuPaste"][1].endswith("\tCtrl+K"), {})
    api.exec("Backend.shortcuts.resetAction('paste'); return true;")

    board, before = api.eval(f"{CB}.json"), state(api)
    api.exec("(function(){function F(o){if(!o)return null;if(o.objectName==='trackNameField_V2')return o;var c=o.children||[];"
             "for(var i=0;i<c.length;i++){var r=F(c[i]);if(r)return r}return null}"
             "var b=F(root.contentItem); for(var i=0;i<b.children.length;i++) if(b.children[i].selectAll){b.children[i].forceActiveFocus(); b.children[i].selectAll()}})(); return true;")
    settle()
    select(api, "a1")
    xdo("key", "ctrl+c")
    xdo("key", "ctrl+v")
    xdo("key", "ctrl+v")
    settle()
    text = api.eval("root.activeFocusItem.text")
    check("in a text field the keys work on the text", api.eval(f"{CB}.json") == board and state(api) == before and text == "V2V2",
          {"text": text})
    xdo("key", "Escape")
    settle()


def check_attributes(api):
    n = undo_count(api)
    xf = {"id": "fx_t", "type": "transform", "name": "transform", "enabled": True,
          "params": {"fposx": 10, "fposy": 20, "fwidth": 320, "fheight": 180}}
    br = {"id": "fx_br", "type": "brightness", "name": "brightness", "enabled": True, "params": {"brightness": 0.4}}
    ct = {"id": "fx_ct", "type": "contrast", "name": "contrast", "enabled": True, "params": {"contrast": 0.2}}
    call(api, f"writeClipEffects('a2', {J([xf, br])}, 'set')")
    call(api, f"writeClipEffects('k1', {J([ct])}, 'set')")
    idle(api)
    n = undo_count(api)
    select(api, "a2")
    run(api, "copy")
    select(api, "k1", "c3")
    api.exec("root.requestActivate(); return true;")
    api.exec(f"{CB}.run('paste_attributes'); return true;")
    dlg = f"{P}.clipboard"
    wait_until(lambda: api.eval("!!root.activeFocusItem") is not None, 5, "dialog")
    settle()
    avail = api.eval(f"{dlg}.availableGroups()")
    check("only the groups the copied clip has are offered", avail == {"transform": True, "other": True}, avail)
    snap("paste_attributes.png")
    xdo("key", "Escape")
    settle()
    check("Esc closes the dialog without a change", undo_count(api) == n, {})
    api.exec(f"{CB}.pasteAttributes(['transform','other']); return true;")
    idle(api)
    k1 = {e["type"]: e["params"] for e in api.eval(f"{P}.clipEffects('k1')")}
    c3 = {e["type"] for e in api.eval(f"{P}.clipEffects('c3')")}
    check("the groups replace those of every selected clip, the rest stays, one step",
          set(k1) == {"transform", "brightness"} and k1["brightness"]["brightness"] == 0.4 and c3 == {"transform", "brightness"}
          and api.eval(f"{P}.clipGrade('c3') !== null") and api.eval(f"{P}.clipEffects('c4').length") == 0
          and undo_count(api) == n + 1 and undo_label(api) == "Paste attributes", {"k1": k1, "c3": sorted(c3)})
    undo_all(api, n)


def check_other_timeline(api):
    call(api, "writeClipEffects('a2', %s, 'xf')" % J([{"id": "fx_t", "type": "transform", "name": "transform", "enabled": True,
                                                    "params": {"fposx": 10, "fposy": 20, "fwidth": 320, "fheight": 180}}]))
    select(api, "a2")
    run(api, "copy")
    T.switch(api, "tl2", 0)
    seek(api, 0.0)
    active(api, "V1")
    run(api, "paste")
    fx = api.eval(f"{P}.clipsModel.count === 1 && {P}.clipEffects({P}.clipsModel.get(0).clipId)")
    p = fx[0]["params"] if fx else None
    check("on a timeline of half the size the transform is rescaled",
          p == {"fposx": 5, "fposy": 10, "fwidth": 160, "fheight": 90}, {"params": p})


def check_selection(api):
    """Real clicks on a clip, a transition and the empty space."""
    load(api, "selection")
    api.exec(f"{P}.applyTransitionById('a1'); return true;")
    idle(api)

    def click(at, mod=None):
        C.xdo("mousemove", "--sync", at[0], at[1])
        if mod:
            C.xdo("keydown", mod)
        C.xdo("click", 1)
        if mod:
            C.xdo("keyup", mod)
        settle()
        return api.eval(f"[{P}.selectedClipId, {P}.selectedClipIds, {P}.selectedTransitionId]")
    trans = api.eval(f"(function(){{var t={P}.transitionItemsByOwner.get('a1'); var p=t.mapToGlobal(t.width/2, 20);"
                     " return [Math.round(p.x), Math.round(p.y)]})()")
    a1 = C.clip_point(api, "a1", 0.3, 0.2)     # (the lower half of V1 is out of view)
    end = api.eval(f"(function(){{var t={P}.transitionItemsByOwner.get('a1'), m=0; {P}.clipsArray().forEach(function(c) {{"
                   " if (c.trackId === 'V1') m = Math.max(m, c.startTime + c.durationSeconds) });"
                   f" var p=t.mapToGlobal(m * {P}.pixelsPerSecond - t.x + 60, 20); return [Math.round(p.x), Math.round(p.y)]}})()")
    one = ["a1", ["a1"], ""]
    got = [click(a1), click(trans), click(a1), click(end), click(trans), click(end), click(a1), click(end, "ctrl")]
    none, only = ["", [], ""], ["", [], "a1"]
    check("a click selects a clip or a transition, not both; on empty space nothing (Ctrl keeps)",
          got == [one, only, one, none, only, none, one, one], {"got": got})


def main():
    api = C.connect()
    load(api, "clipboard", FIX)
    check_basic(api)
    check_refusals(api)
    check_tracks(api)
    check_transition(api)
    check_title_effect(api)
    check_cut(api)
    check_menu_and_keys(api)
    check_attributes(api)
    check_other_timeline(api)
    check_selection(api)
    load(api, "clipboard2", FIX)
    check_append(api)
    load(api, "clipboard3", FIX)
    check("another project empties the clipboard", api.eval(f"{CB}.json") == "", {})
    return finish()


if __name__ == "__main__":
    sys.exit(main())
