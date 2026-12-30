#!/usr/bin/env python3
"""The Transition tab: the types as cards, and the settings beside or below them.

  - every type is on one card; the one in use is marked and in sight
  - a click changes the type in place: one undo step, length and wipe settings stay
  - the picture on a card has the shape the preview really has, for every type; the pointer's
    place is the progress, in the middle at rest
  - search, categories, favourites; narrow and wide
  - a locked track, a sound transition, nothing selected

Run through run_app.sh, see tests/manifest.py ("transition-panel").
"""
import io
import json
import os
import subprocess
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import P, R, T, all_clips, call, clear_notice, connect, idle, load, undo_count, undo_label  # noqa: E402
from test_app_clip_monitor import check, drag, find, rect, settle, snap, xd  # noqa: E402
from test_app_grade_keyframes import grab, seek  # noqa: E402

W = "editingWorkspaceLoader.item"
PICTURES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src", "images", "transitions")
SECTIONS = {
    "Dissolve": ["crossfade"],
    "Wipe": ["bar-wipe-lr", "bar-wipe-tb", "diagonal-tl", "diagonal-tr"],
    "Box": ["box-wipe-br", "box-wipe-bl", "box-wipe-rc"],
    "Doors": ["barndoor-v", "barndoor-h", "barndoor-dbl", "barndoor-dtl", "barnvee-u"],
    "Iris": ["iris-rect", "four-box-wipe-ci"],
    "Clock": ["clock-cw12"]}
TYPES = sum(SECTIONS.values(), [])


def flat(name, colour):
    f = os.path.join(R.WORK, name)
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"color={colour}:size=640x360:rate=25:duration=4", "-c:v", "libx264", "-pix_fmt", "yuv420p", f], check=True)
    return "file://" + f


def main():
    c = T.clip
    red, blue = flat("red.mp4", "red"), flat("blue.mp4", "blue")
    api = connect()
    tr = dict(hasTransition=True, transitionDuration=2.0, transitionCutOffset=1.0)
    load(api, "trp", [c("a", "V1", "pic_a.mp4", 0.0, 4.0, itemPath=red, transitionType="dissolve", transitionOriginalBId="b", transitionOriginalStartB=2.0, **tr),
                      c("b", "V1", "pic_a.mp4", 2.0, 4.0, itemPath=blue),
                      c("s", "A1", "pic_a.mp4", 0.0, 4.0, vid=False, hasA=True, transitionType="crossfade", transitionOriginalBId="t", transitionOriginalStartB=2.0, **tr),
                      c("t", "A1", "pic_a.mp4", 2.0, 4.0, vid=False, hasA=True)])
    api.exec("root.requestActivate(); return true;")

    def select(cid):
        api.exec(f"{P}.clearTransitionSelection(); if ({json.dumps(cid)}) {P}.selectedTransitionId = {json.dumps(cid)}; return true;"); settle()

    def shown():
        return find(api, W, "transitionBrowser", "o.shownSections.map(function(s){return [s.name, s.items.map(function(p){return p.type})]})")

    def reveal(t):
        find(api, W, "transitionBrowser", f"(o.reveal({json.dumps(t)}), true)"); settle()

    def point(name, fx=0.5, fy=0.5):
        x, y, w, h, vis = rect(api, W, name)
        assert vis, name + " is not visible"
        xd("mousemove", "--sync", round(x + w * fx), round(y + h * fy)); settle()

    def press(name, **kw):
        point(name, **kw); xd("click", 1); settle()

    def away():
        xd("mousemove", "--sync", 1000, 12); settle()

    def words(text):
        press("transitionSearch"); xd("key", "ctrl+a"); xd("key", "BackSpace")
        if text:
            xd("type", "--delay", 15, text)
        settle()

    def info():
        k = next(k for k in all_clips(api) if k["clipId"] == "a")
        return [k["transitionType"], round(k["transitionDuration"], 3), k.get("transitionBorder", 0), k.get("transitionInvert", False)]

    marked = lambda: [t for t in TYPES if find(api, W, "transitionCard_" + t, "o.current") is True]  # noqa: E731
    visible = lambda name: (rect(api, W, name) or [0] * 5)[4] is True  # noqa: E731

    def in_sight(t):
        _, y, _, h, _ = rect(api, W, "transitionCard_" + t)
        _, ly, _, lh, _ = rect(api, W, "transitionList")
        return ly - 1 <= y and y + h <= ly + lh + 1

    def set_width(px):
        x, y, w, h, _ = rect(api, W, "monitorTabs")
        right = rect(api, W, "clipMonitorCollapse")
        edge = right[0] + right[2]
        drag(api, edge + 1, y + 200, edge + 1 + px - w, y + 200); away()
        return rect(api, W, "monitorTabs")[2]

    # ---- nothing selected, then the dissolve
    check("nothing selected: no cards", not visible("transitionBrowser"), {})
    select("a")
    check("every type of the program, once", shown() == [[k, v] for k, v in SECTIONS.items()]
          and sorted(TYPES) == sorted(api.eval(f"{P}.availableTransitionTypes.map(function(t){{return t.nick}})")), {"shown": shown()})
    check("Dissolve is marked, wipe settings are hidden", marked() == ["crossfade"] and not visible("transitionSoftness")
          and find(api, W, "transitionTitle", "o.text") == "Dissolve", {"marked": marked()})
    away(); snap("transition_panel_normal.png")

    # ---- a click
    n = undo_count(api)
    press("transitionCard_crossfade")
    check("the type in use clicked: nothing", undo_count(api) == n and info()[0] == "dissolve", {"info": info()})
    reveal("bar-wipe-lr"); press("transitionCard_bar-wipe-lr"); idle(api)
    check("a wipe clicked: changed in place, one step", info() == ["bar-wipe-lr", 2.0, 0, False] and undo_count(api) == n + 1
          and undo_label(api) == "Change transition type" and marked() == ["bar-wipe-lr"] and api.eval(f"{P}.selectedTransitionId") == "a", {"info": info(), "marked": marked()})
    check("its settings are there", visible("transitionSoftness") and visible("transitionInvert") and find(api, W, "transitionTitle", "o.text") == "Bar Wipe (H)", {})
    find(api, W, "transitionInvert", "(o.toggle(), o.toggled(), true)"); idle(api)
    reveal("iris-rect"); press("transitionCard_iris-rect"); idle(api)
    check("another wipe keeps length and direction", info() == ["iris-rect", 2.0, 0, True], {"info": info()})
    for _ in range(3):
        call(api, "undo()"); idle(api)
    check("undone: the dissolve, marked again", info() == ["dissolve", 2.0, 0, False] and marked() == ["crossfade"], {"info": info(), "marked": marked()})

    # ---- narrow and wide
    for px, name, wide in ((250, "narrow", False), (760, "wide", True)):
        w = set_width(px)
        b, s = rect(api, W, "transitionBrowser"), rect(api, W, "transitionTitle")
        beside = s[0] >= b[0] + b[2]
        lx, _, lw, _, _ = rect(api, W, "transitionList")
        cards = [rect(api, W, "transitionCard_" + t) for t in TYPES]
        check(f"{name}: settings {'beside' if wide else 'below'}, the cards inside", abs(w - px) < 40 and beside is wide and (wide or s[1] >= b[1] + b[3])
              and all(k[0] >= lx and k[0] + k[2] <= lx + lw for k in cards), {"width": w, "browser": b, "title": s})
        snap(f"transition_panel_{name}.png")

    # ---- the shapes: the real preview, the mask, the card
    first, second = (np.asarray(Image.open(os.path.join(PICTURES, f)).convert("RGB")).astype(float) for f in ("from.png", "to.png"))
    clear = np.abs(first - second).sum(axis=2) > 90       # where the two pictures can be told apart

    def on_card(t):
        """(share of the new picture's pixels, the pixels) as the card is drawn on the screen"""
        x, y, w, h, _ = rect(api, W, "transitionPicture_" + t)
        raw = subprocess.run(["import", "-window", "root", "-crop", f"{round(w)}x{round(h)}+{round(x)}+{round(y)}", "+repage", "ppm:-"], capture_output=True, check=True).stdout
        return np.asarray(Image.open(io.BytesIO(raw)).convert("RGB").resize((192, 108), Image.BILINEAR)).astype(float)

    def newer(a):
        return np.abs(a - second).sum(axis=2) < np.abs(a - first).sum(axis=2)
    star = np.zeros((108, 192), bool); star[:52, 140:] = True          # (the star is on the picture here)
    worst = {}
    for t in TYPES:
        if t == "crossfade":
            continue
        reveal(t); press("transitionCard_" + t, fx=0.3, fy=0.9); idle(api)
        seek(api, 2.6)                                                 # 0.3 of the 2 s
        p = grab(api)
        real = np.asarray(Image.fromarray((p[:, :, 2] > p[:, :, 0]).astype(np.uint8) * 255).resize((192, 108), Image.BILINEAR)) > 127
        point("transitionCard_" + t, fx=0.3, fy=0.9)
        progress = find(api, W, "transitionPicture_" + t, "o.progress")
        card = newer(on_card(t))
        away()
        rest = newer(on_card(t))
        mask = np.asarray(Image.open(os.path.join(PICTURES, t + ".png"))) / 255
        ok = clear & ~star
        worst[t] = [round(float((real != (mask <= 0.3)).mean()), 3), round(float((real != card)[ok].mean()), 3),
                    round(float((rest != (mask <= 0.5))[clear].mean()), 3), round(progress, 3)]
    check("every wipe: mask, card and preview have the same shape; at rest the middle", all(w[0] < 0.03 and w[1] < 0.05 and w[2] < 0.05 and abs(w[3] - 0.3) < 0.02 for w in worst.values()), worst)
    reveal("crossfade")
    away()
    mix = float(np.abs(on_card("crossfade") - (first + second) / 2).mean())
    check("the dissolve is a mix", mix < 6, {"difference": mix})
    reveal("clock-cw12"); point("transitionCard_clock-cw12", fx=0.7)
    snap("transition_panel_pointer.png")

    # ---- another transition selected: its type is in sight
    set_width(420)
    find(api, W, "transitionBrowser", "(o.showCategory('All'), true)")
    select("")
    select("a")
    check("the type in use is in sight", marked() == [TYPES[-1]] and in_sight(TYPES[-1]), {"marked": marked()})

    # ---- search, categories, favourites
    words("diag")
    check("search", shown() == [["Wipe", ["diagonal-tl", "diagonal-tr"]], ["Doors", ["barndoor-dbl", "barndoor-dtl"]]], {"shown": shown()})
    press("transitionCategory_Doors")
    check("a category", shown() == [["Doors", SECTIONS["Doors"]]], {"shown": shown()})
    n = undo_count(api)
    point("transitionCard_barndoor-v"); press("transitionStar_barndoor-v")
    press("transitionCategory_Favourites")
    check("a star: a favourite, the type is not changed", shown() == [["Favourites", ["barndoor-v"]]] and undo_count(api) == n
          and api.eval("Backend.getSetting('transitions/favourites', '')") == "barndoor-v" and api.eval("Backend.getSetting('effects/favourites', '')") == "", {"shown": shown()})
    press("transitionCategory_All")

    # ---- locked, sound
    api.exec(f"{P}.setTrackLocked('V1', true); return true;"); settle(); clear_notice(api)
    before = info(); n = undo_count(api)
    reveal("barndoor-v"); press("transitionCard_barndoor-v")
    check("a locked track: no change", info() == before and undo_count(api) == n and find(api, W, "transitionBrowser", "o.enabled") is False, {"info": info()})
    api.exec(f"{P}.setTrackLocked('V1', false); return true;"); settle()
    select("s")
    check("a sound transition: Crossfade, no cards", not visible("transitionBrowser") and find(api, W, "transitionTitle", "o.text") == "Crossfade", {})
    snap("transition_panel_sound.png")
    select("")
    check("nothing selected again", not visible("transitionBrowser") and not visible("transitionTitle"), {})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
