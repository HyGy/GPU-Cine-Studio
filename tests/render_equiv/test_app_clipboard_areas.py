#!/usr/bin/env python3
"""The cut / copy / paste keys follow the area clicked last.

  1  effect card: Ctrl+C / X / V, card menu; paste appends to the selected clips
  2  keyframe editor: Ctrl / Shift / rubber band selection, moving and deleting
     together, copy / paste at the playhead, another parameter refused
  3  Project Bin item: Copy, then Paste places it at the playhead
  4  Colour workspace: Copy / Paste are Copy / Paste grade

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import *  # noqa: F401,F403
import clip_common as C

CB = f"{P}.clipboard"
KF = [{"t": 0.5, "v": 0.1}, {"t": 1.0, "v": 0.2}, {"t": 2.0, "v": 0.3}]
FX = [{"id": "fx_b", "type": "brightness", "name": "brightness", "enabled": True, "params": {"brightness": {"kf": KF}}},
      {"id": "fx_ct", "type": "contrast", "name": "contrast", "enabled": True,
       "params": {"contrast": {"kf": [{"t": 1.0, "v": 0.1}]}}}]


def walk(pred):
    """JS: every visible item matching pred (it)."""
    return ("(function(){var out=[],seen=[];function f(it){if(!it||seen.indexOf(it)>=0)return;seen.push(it);"
            "if(it.visible===false)return; if(" + pred + ")out.push(it);"
            "var c=it.children;if(c)for(var i=0;i<c.length;i++)f(c[i]); if(it.contentItem)f(it.contentItem)}"
            "f(root.contentItem.parent || root.contentItem);return out})()")


def pos(api, js_item, x="it.width/2", y="it.height/2"):
    return api.eval(f"(function(){{var it={js_item}; var p=it.mapToGlobal({x},{y}); return [Math.round(p.x),Math.round(p.y)]}})()")


def click(at, button=1, mod=None):
    xdo("mousemove", "--sync", at[0], at[1])
    if mod:
        xdo("keydown", mod)
    xdo("click", button)
    if mod:
        xdo("keyup", mod)
    settle()


def editor(param):
    return walk(f"it.plotArea!==undefined && it.paramName==='{param}' && it.plotArea.width>100") + "[0]"


def dot(api, param, i):
    return pos(api, editor(param), "0", "0") and api.eval(
        f"(function(){{var e={editor(param)}; var k=e.keyframes[{i}]; var p=e.plotArea.mapToGlobal(e.xForT(k.t),e.yForV(k.v));"
        " return [Math.round(p.x),Math.round(p.y)]})()")


def kfs(api, cid, fx="fx_b", param="brightness"):
    e = [x for x in api.eval(f"{P}.clipEffects({J(cid)})") if x["id"] == fx]
    v = e[0]["params"][param] if e else None
    return [(round(k["t"], 3), round(k["v"], 3)) for k in v["kf"]] if isinstance(v, dict) else v


def fx_types(api, cid):
    return [e["type"] for e in api.eval(f"{P}.clipEffects({J(cid)})")]


def select(api, cid):
    api.exec(f"{P}.selectOnly({J(cid)}); return true;")
    settle()


def key(api, k):
    xdo("key", k)
    idle(api)


def card(api, name):
    title = walk(f"it.text==={J(name)} && it.font && it.font.bold && it.mapToGlobal(0,0).y<550") + "[0]"
    wait_until(lambda: api.eval(f"!!{title}") is True, 15, "card " + name)
    settle()
    return pos(api, title, "40", "it.height/2")


def check_effect(api):
    api.exec('root.currentWorkspace = "Effects"; root.requestActivate(); return true;')
    select(api, "k1")
    at = card(api, "Brightness (frei0r)")
    click(at)
    check("a click on a card picks it", api.eval(f"[{CB}.area, {CB}.stackEffectId]") == ["stack", "fx_b"],
          {"got": api.eval(f"[{CB}.area, {CB}.stackEffectId]")})
    n, base = undo_count(api), state(api)
    key(api, "ctrl+c")
    check("Ctrl+C copies the effect, not the clip", json.loads(api.eval(f"{CB}.json"))["kind"] == "effect" and state(api) == base, {})
    snap("effect_card.png")
    click(clip_point(api, "a2"))
    select(api, "a2")
    key(api, "ctrl+v")
    fx = api.eval(f"{P}.clipEffects('a2')")
    check("Ctrl+V adds it to the selected clip with a new id and its keyframes",
          len(fx) == 1 and fx[0]["id"] != "fx_b" and fx[0]["params"]["brightness"]["kf"] == KF
          and undo_count(api) == n + 1 and undo_label(api) == "Paste effect", {"fx": fx, "label": undo_label(api)})
    api.exec(f"{P}.selectOnly('a1'); {P}.toggleSelection('a2'); return true;")
    key(api, "ctrl+v")
    check("on several clips: at the end of each stack, one step",
          fx_types(api, "a1") == ["brightness"] and fx_types(api, "a2") == ["brightness", "brightness"] and undo_count(api) == n + 2, {})
    undo_all(api, n)
    check("undo gives the exact old state", state(api) == base, {})

    select(api, "k1")
    click(card(api, "Brightness (frei0r)"))
    key(api, "ctrl+x")
    check("Ctrl+X removes the card", fx_types(api, "k1") == ["contrast"] and undo_label(api) == "Cut effect" and "k1" in layout(api),
          {"fx": fx_types(api, "k1"), "label": undo_label(api)})
    undo_all(api, n)
    at = card(api, "Contrast (frei0r)")
    click(at, 3)
    item = walk("it.objectName==='effectCopy'") + "[0]"
    wait_until(lambda: api.eval(f"!!{item}") is True, 10, "card menu")
    click(pos(api, item))
    check("card menu Copy", json.loads(api.eval(f"{CB}.json"))["effect"]["type"] == "contrast", {})

    call(api, "setTrackLocked('V1', true)")
    select(api, "a2")
    before = state(api)
    api.exec(f"{CB}.run('paste'); return true;")
    idle(api)
    check("paste onto a locked clip does nothing", state(api) == before and api.eval(f"{CB}.can('paste')") is False, {})
    undo_all(api, n)


def check_keyframes(api):
    api.exec('root.currentWorkspace = "Effects"; root.requestActivate(); return true;')
    select(api, "k1")
    insp = walk("it.toggleParamExpanded!==undefined") + "[0]"
    api.exec(f"var i={insp}; i.expandParam('fx_b:brightness'); i.expandParam('fx_ct:contrast'); return true;")
    wait_until(lambda: api.eval(f"!!{editor('brightness')}") is True, 20, "keyframe editor")
    idle(api)
    n, base = undo_count(api), state(api)
    sel = lambda: [round(t, 3) for t in api.eval(f"{CB}.kfTimes")]
    click(dot(api, "brightness", 0))
    check("click selects one", sel() == [0.5] and api.eval(f"{CB}.area") == "keyframes", {"sel": sel()})
    click(dot(api, "brightness", 2), mod="ctrl")
    check("Ctrl+click adds one", sorted(sel()) == [0.5, 2.0] and state(api) == base, {"sel": sel()})
    click(dot(api, "brightness", 0))
    click(dot(api, "brightness", 2), mod="shift")
    check("Shift+click selects the range", sorted(sel()) == [0.5, 1.0, 2.0], {"sel": sel()})
    plot = editor("brightness") + ".plotArea"
    a = pos(api, plot, "2", "3")
    b = pos(api, plot, f"{editor('brightness')}.xForT(1.3)", "it.height-3")
    drag(a, b)
    check("rubber band selects what it covers, adds no point", sorted(sel()) == [0.5, 1.0] and state(api) == base, {"sel": sel()})
    snap("keyframes_selected.png")

    # drag the first of the two right: both move by the same step
    p0 = dot(api, "brightness", 0)
    x = api.eval(f"(function(){{var e={editor('brightness')}; return e.plotArea.mapToGlobal(e.xForT(0.74),0).x}})()")
    drag(p0, [int(x), p0[1]])
    idle(api)
    got = kfs(api, "k1")
    d = round(got[0][0] - 0.5, 3)
    check("dragging moves the selection together", d > 0.1 and round(got[1][0] - 1.0, 3) == d and got[2] == (2.0, 0.3)
          and undo_count(api) == n + 1 and undo_label(api) == "Move 2 keyframes" and len(sel()) == 2,
          {"kfs": got, "label": undo_label(api), "sel": sel()})
    undo_all(api, n)

    idle(api)
    wait_until(lambda: api.eval(f"!!{editor('brightness')}") is True, 20, "editor again")
    click(dot(api, "brightness", 0))
    click(dot(api, "brightness", 1), mod="ctrl")
    key(api, "Delete")
    check("Delete removes the selected keyframes, not the clip", kfs(api, "k1") == [(2.0, 0.3)] and "k1" in layout(api)
          and undo_count(api) == n + 1 and undo_label(api) == "Remove 2 keyframes", {"kfs": kfs(api, "k1"), "label": undo_label(api)})
    undo_all(api, n)
    check("undo gives the exact old state", state(api) == base, {})

    idle(api)
    click(dot(api, "brightness", 0))
    click(dot(api, "brightness", 1), mod="ctrl")
    key(api, "ctrl+c")
    d = json.loads(api.eval(f"{CB}.json"))
    check("Ctrl+C copies the keyframes", d["kind"] == "keyframes" and len(d["keys"]) == 2, d)
    seek(api, 9.4)                      # k1 starts at 8: media time 1.4
    key(api, "ctrl+v")
    want = [(0.5, 0.1), (1.0, 0.2), (1.4, 0.1), (1.9, 0.2), (2.0, 0.3)]
    check("Ctrl+V puts them at the playhead, the same distance apart", kfs(api, "k1") == want
          and undo_count(api) == n + 1 and undo_label(api) == "Paste 2 keyframes", {"kfs": kfs(api, "k1"), "notice": notice(api)})
    undo_all(api, n)
    idle(api)
    click(dot(api, "contrast", 0))
    before = state(api)
    clear_notice(api)
    key(api, "ctrl+v")
    check("another parameter refuses them", state(api) == before and "do not fit contrast" in notice(api), {"notice": notice(api)})
    click(dot(api, "brightness", 0))
    seek(api, 10.9)
    before = state(api)
    clear_notice(api)
    key(api, "ctrl+v")
    check("outside the clip: refused", state(api) == before and "outside the clip" in notice(api), {"notice": notice(api)})


def check_bin(api):
    api.exec('root.currentWorkspace = "Editing"; root.requestActivate(); return true;')
    idle(api)
    row = lambda name: walk(f"it.text==={J(name)} && it.width>0 && it.mapToGlobal(0,0).x<300") + "[0]"
    n, base = undo_count(api), state(api)
    click(pos(api, row("bars.mp4"), "10"))
    key(api, "ctrl+c")
    d = json.loads(api.eval(f"{CB}.json"))
    check("Ctrl+C in the bin copies the item", d["kind"] == "bin" and d["item"]["itemName"] == "bars.mp4"
          and api.eval(f"{CB}.can('cut')") is False and state(api) == base, d)
    api.exec(f"{P}.setActiveTrack('V2'); return true;")
    seek(api, 3.0)
    key(api, "ctrl+v")
    new = [c for c in all_clips(api) if c["clipId"].startswith("clip_")]
    check("Ctrl+V places it at the playhead on the active track",
          [(c["trackId"], round(c["startTime"], 3), round(c["durationSeconds"], 3)) for c in new] == [("V2", 3.0, 4.0)]
          and undo_count(api) == n + 1 and undo_label(api) == "Paste clip", {"new": new, "notice": notice(api)})
    undo_all(api, n)
    seek(api, 5.0)
    before = state(api)
    clear_notice(api)
    key(api, "ctrl+v")
    check("no room: nothing is overwritten", state(api) == before and "turn on Push" in notice(api), {"notice": notice(api)})

    click(pos(api, row("pic_a.mp4"), "10"), 3)
    item = walk("it.objectName==='binCopy'") + "[0]"
    wait_until(lambda: api.eval(f"!!{item}") is True, 10, "bin menu")
    click(pos(api, item))
    seek(api, 4.0)
    key(api, "ctrl+v")
    new = sorted((c["trackId"], round(c["startTime"], 3), c["isLinked"]) for c in all_clips(api) if c["clipId"].startswith("clip_"))
    check("bin menu Copy; a clip with sound gets its linked audio", new == [("A2", 4.0, True), ("V2", 4.0, True)],
          {"new": new, "notice": notice(api)})
    undo_all(api, n)


def check_colour(api):
    api.exec('root.currentWorkspace = "Editing"; root.requestActivate(); return true;')
    select(api, "c3")
    api.exec('root.currentWorkspace = "Colour"; return true;')
    idle(api)
    n, board = undo_count(api), api.eval(f"{CB}.json")
    m = "(function(){var o={};for(var i=0;i<editMenu.count;i++){var it=editMenu.itemAt(i);if(it.objectName)o[it.objectName]=it.enabled}return o})()"
    got = api.eval(m)
    check("Colour: Cut and Paste off, Copy on", [got["menuCut"], got["menuCopy"], got["menuPaste"]] == [False, True, False]
          and api.eval("[cutBtn.enabled, copyBtn.enabled, pasteBtn.enabled]") == [False, True, False], got)
    key(api, "ctrl+c")
    select(api, "k1")
    check("then Paste is on", api.eval("pasteBtn.enabled") is True, {})
    key(api, "ctrl+v")
    check("Ctrl+C / Ctrl+V copy the grade, the clipboard of the timeline stays",
          api.eval(f"{P}.clipGrade('k1') !== null") and fx_types(api, "k1") == ["brightness", "contrast"]
          and undo_count(api) == n + 1 and undo_label(api) == "Paste grade" and api.eval(f"{CB}.json") == board,
          {"label": undo_label(api), "steps": undo_count(api) - n})
    undo_all(api, n)


def main():
    api = C.connect()
    clip_list = C.clips()
    for c in clip_list:
        if c["clipId"] == "k1":
            c["effects"] = J(FX)
    load(api, "areas", clip_list)
    api.exec(f"{P}.setTrackHeight(50); {P}.rippleEditEnabled = false; return true;")
    idle(api)
    check_effect(api)
    check_keyframes(api)
    check_bin(api)
    check_colour(api)
    return finish()


if __name__ == "__main__":
    sys.exit(main())
