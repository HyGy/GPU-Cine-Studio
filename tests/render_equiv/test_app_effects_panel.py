#!/usr/bin/env python3
"""The Effects panel: categories, cards, search, favourites, "+", drag, the line under the pointer.

  - every effect of the catalogue is on one card, with a picture, in one category
  - 220 px wide (the smallest): one column, nothing cut off; wider: more columns
  - the wheel and two fingers on a touchpad scroll the cards
  - a plain click adds nothing; "+" adds to the selected clips, a drag to the clip under it
  - greyed out without a selected clip of the right kind
  - the hook for a live preview: effect and position, then "left"

Run through run_app.sh, see tests/manifest.py ("effects-panel").
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import P, R, T, all_clips, call, clip_point, connect, idle, load, undo_count  # noqa: E402
from test_app_clip_monitor import check, drag, find, rect, settle, snap, wait_until, xd  # noqa: E402

J = json.dumps
W = "editingWorkspaceLoader.item"
PANEL = ("(function(){function G(o){if(!o)return null;if(o.categories&&o.applyPreset)return o;var c=o.children||[];"
         "for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}return G(" + W + ")})()")
IN_SECTIONS = {
    "Colour": ["colorbalance", "gamma", "lut3d", "brightness", "contrast", "curves"],
    "Stylize": ["blur", "mosaic", "sharpen", "glow", "vignette", "grain"],
    "Shape": ["transform", "crop", "flip", "rotate"],
    "Compositing": ["imageoverlay", "colorkey", "fade"],
    "Audio": ["volume"]}


def main():
    api = connect()
    c = T.clip
    load(api, "fxp", [c("a", "V1", "bars.mp4", 0.0, 4.0), c("b", "V1", "full.mp4", 5.0, 4.0), c("s", "A1", "pic_a.mp4", 0.0, 4.0, vid=False, hasA=True)])
    api.exec("root.currentWorkspace = 'Effects'; root.requestActivate(); return true;"); idle(api)

    def shown():
        """[[section, [types]]] as the panel has it"""
        return api.eval(f"{PANEL}.shownSections.map(function(s){{return [s.name, s.items.map(function(p){{return p.type}})]}})")

    def middle(name):
        x, y, w, h, vis = rect(api, PANEL, name)
        assert vis, name + " is not visible"
        return x + w / 2, y + h / 2

    def point(name):
        x, y = middle(name)
        xd("mousemove", "--sync", int(x), int(y)); settle()

    def press(name):
        point(name); xd("click", 1); settle()

    def words(text):
        press("effectSearch"); xd("key", "ctrl+a"); xd("key", "BackSpace")
        if text:
            xd("type", "--delay", 15, text)
        settle()

    def effects(cid):
        e = next(k["effects"] for k in all_clips(api) if k["clipId"] == cid)
        return [x["type"] for x in (json.loads(e) if e else [])]

    def card(t, body):
        return find(api, PANEL, "effectCard_" + t, body)

    def wide(px):
        x, y, w, h = api.eval(f"(function(){{var p={PANEL},g=p.mapToGlobal(0,0);return [g.x,g.y,p.width,p.height]}})()")
        drag(api, x + w + 1, y + h / 2, x + px + 1, y + h / 2)
        xd("mousemove", "--sync", 900, 20); settle()
        return api.eval(PANEL + ".width")

    def away():
        xd("mousemove", "--sync", 900, 20); settle()

    # ---- all of them, at the smallest and at larger widths
    types = sorted(sum(IN_SECTIONS.values(), []))
    catalogue = sorted(i["type"] for i in api.tool("list_effect_types")["effectTypes"])
    check("All: every effect once, under its heading", shown() == [[k, v] for k, v in IN_SECTIONS.items()], {"shown": shown()})
    check("the AI's list has the same effects", catalogue == types, {"catalogue": catalogue})
    status = {t: find(api, PANEL, "effectPicture_" + t, "o.status") for t in types}
    check("every card has its picture", all(s == 1 for s in status.values()), status)
    api.exec(f"{P}.selectOnly('a'); return true;"); settle()
    columns = {}
    for px, name in ((150, "narrow"), (280, "normal"), (600, "wide")):
        w = wide(px)
        columns[name] = find(api, PANEL, "effectList", "o.columns")
        x, _, lw, _, _ = rect(api, PANEL, "effectList")
        ends = [rect(api, PANEL, "effectCard_" + t) for t in types]
        check(f"{name}: the cards are inside the list", all(r[0] >= x and r[0] + r[2] <= x + lw and r[2] >= 80 for r in ends), {"width": w, "columns": columns[name]})
        check(f"{name}: the width", w == max(220, px) or abs(w - px) <= 3, {"width": w})
        snap(f"effects_panel_{name}.png")
    check("more room, more columns", columns["narrow"] == 1 and columns["normal"] == 2 and columns["wide"] >= 5, columns)
    wide(280)

    # ---- scrolling
    x, y = middle("effectList")
    top = lambda: find(api, PANEL, "effectList", "o.contentY")  # noqa: E731
    xd("mousemove", "--sync", int(x), int(y)); xd("click", 5); settle()
    a = top()
    api.touchpad(x, y, dy=-15, n=8); settle()
    b = top()
    api.touchpad(x, y, dy=-120, n=60); settle()
    end = find(api, PANEL, "effectList", "o.contentY === o.contentHeight - o.height")
    check("the wheel and the touchpad scroll, to the end and no further", 0 < a < b and end is True, {"wheel": a, "touchpad": b, "end": top()})

    # ---- categories
    for name, want in IN_SECTIONS.items():
        press("effectCategory_" + name)
        check(f"category {name}", shown() == [[name, want]] and top() == 0, {"shown": shown()})
    press("effectCategory_Favourites")
    check("no favourites yet: a hint", shown() == [["Favourites", []]] and find(api, PANEL, "effectsEmpty", "o.visible") is True, {"shown": shown()})

    # ---- search: in all categories
    words("ro")
    check("search looks everywhere", shown() == [["Shape", ["crop", "rotate"]], ["Compositing", ["colorkey", "fade"]]], {"shown": shown()})
    away(); snap("effects_panel_search.png")
    words("qqq")
    check("nothing found: it says so", shown() == [] and find(api, PANEL, "effectsEmpty", "o.visible") is True, {"shown": shown()})
    press("effectCategory_Stylize")
    check("a category ends the search", shown() == [["Stylize", IN_SECTIONS["Stylize"]]] and find(api, PANEL, "effectSearch", "o.text") == "", {"shown": shown()})

    # ---- favourites
    setting = lambda: api.eval("Backend.getSetting('effects/favourites', '')")  # noqa: E731
    point("effectCard_blur"); press("effectStar_blur")
    point("effectCard_glow"); press("effectStar_glow")
    check("two stars, kept in the settings", setting() == "blur,glow", {"setting": setting()})
    press("effectCategory_Favourites")
    check("Favourites shows them", shown() == [["Favourites", ["blur", "glow"]]], {"shown": shown()})
    snap("effects_panel_favourites.png")
    point("effectCard_blur"); press("effectStar_blur")
    check("a star off again", shown() == [["Favourites", ["glow"]]] and setting() == "glow", {"shown": shown(), "setting": setting()})

    # ---- the line and the hook
    press("effectCategory_Stylize"); away()
    api.exec(f"var p={PANEL}; Backend.setSetting('test/hover', '');"
             "p.effectHovered.connect(function(e, x){Backend.setSetting('test/hover', e.type + ' ' + x.toFixed(2))});"
             "p.effectHoverLeft.connect(function(){Backend.setSetting('test/hover', Backend.getSetting('test/hover', '') + ' left')}); return true;")
    heard = lambda: api.eval("Backend.getSetting('test/hover', '')")  # noqa: E731
    x, y, w, h, _ = rect(api, PANEL, "effectCard_mosaic")
    for part in (0.25, 0.7):
        xd("mousemove", "--sync", round(x + w * part), int(y + h * 0.4)); settle()
        line = rect(api, PANEL, "effectLine_mosaic")
        t, v = heard().split()[:2]
        check(f"the line is at the pointer ({part}), and the hook says so", line[4] is True and abs(line[0] - x - w * part) <= 1.5 and t == "mosaic" and abs(float(v) - part) < 0.02,
              {"line": line, "heard": heard()})
    snap("effects_panel_line.png")
    away()
    check("gone with the pointer", heard().endswith(" left") and rect(api, PANEL, "effectLine_mosaic")[4] is False, {"heard": heard()})

    # ---- adding
    api.exec(f"{P}.selectOnly('a'); return true;"); settle()
    n = undo_count(api)
    press("effectCard_blur")
    check("a plain click adds nothing", undo_count(api) == n and effects("a") == [], {"a": effects("a")})
    press("effectAdd_blur"); idle(api)
    check('"+" adds to the selected clip, one step', effects("a") == ["blur"] and effects("b") == [] and undo_count(api) == n + 1, {"a": effects("a"), "b": effects("b")})
    call(api, "undo()"); idle(api)
    api.exec(f"{P}.selectedClipIds = ['a', 'b']; return true;"); settle()
    point("effectCard_blur"); press("effectAdd_blur"); idle(api)
    check('"+" with two clips: both, one step', effects("a") == ["blur"] and effects("b") == ["blur"] and undo_count(api) == n + 1, {"a": effects("a"), "b": effects("b")})
    call(api, "undo()"); idle(api)

    api.exec(f"{P}.selectOnly('a'); return true;"); settle()
    x, y = middle("effectCard_mosaic")
    drag(api, x, y, *clip_point(api, "b", fy=0.2)); idle(api)
    check("dragged onto the other clip: only that one", effects("b") == ["mosaic"] and effects("a") == [], {"a": effects("a"), "b": effects("b")})
    to = clip_point(api, "s", fy=0.2)
    check("the sound clip is on the screen", to[1] < api.eval("root.y + root.height") - 5, {"point": to})
    drag(api, x, y, *to, hold=lambda: snap("effects_panel_drag.png")); idle(api)
    check("not onto a sound clip", effects("s") == [], {"s": effects("s")})

    # ---- greyed out
    usable = lambda: {t: card(t, "o.hasTarget") for t in ("blur", "volume")}  # noqa: E731
    press("effectCategory_All")
    api.exec(f"{P}.selectOnly('a'); return true;"); settle()
    check("a video clip: picture effects only", usable() == {"blur": True, "volume": False}, usable())
    api.exec(f"{P}.selectOnly('s'); return true;"); settle()
    check("a sound clip: Volume only", usable() == {"blur": False, "volume": True}, usable())
    api.exec(f"{P}.selectOnly(''); return true;"); settle()
    n = undo_count(api)
    press("effectCategory_Stylize"); point("effectCard_blur"); press("effectAdd_blur")
    check('nothing selected: all grey, "+" does nothing', card("blur", "o.hasTarget") is False and undo_count(api) == n, {})
    snap("effects_panel_grey.png")

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
