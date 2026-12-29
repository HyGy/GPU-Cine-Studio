#!/usr/bin/env python3
"""The Generators tab of the Project Bin (Editing); the Transition and Title tabs beside the Clip Monitor.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import hashlib
import json
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, P, R, T, all_clips, check, clear_notice, clip_point, idle, notice, undo_count, undo_label, wait_until, call, load  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402
from test_app_clip_monitor import drag, find, rect, settle, click, snap, xd  # noqa: E402

W = "editingWorkspaceLoader.item"
c = T.clip
#   V1: a 0..4 (all of the file), d 5..9, b 12..14 ->(dissolve) e 14..16; V2: k 10..14
CLIPS = [c("a", "V1", "bars.mp4", 0.0, 4.0), c("d", "V1", "bars.mp4", 5.0, 4.0),
         c("b", "V1", "bars.mp4", 12.0, 2.5, hasTransition=True, transitionDuration=1.0, transitionType="crossfade",
           transitionCutOffset=0.5, transitionOriginalBId="e", transitionOriginalStartB=14.0),
         c("e", "V1", "full.mp4", 13.5, 2.5, off=0.5), c("k", "V2", "full.mp4", 10.0, 4.0)]


def fonts(api, title):
    """What is pointed at in the font lists is on the (paused) picture at once."""
    desc = lambda: json.loads(api.eval(f"JSON.stringify({P}.clipTitleParams({title!r}))"))["font-desc"]  # noqa: E731
    x0, y0, w0, h0 = api.eval(f"(function(){{var m={W}.projectMonitor || null; if(!m) return [968,140,627,410]; var p=m.mapToGlobal(0,0); return [p.x,p.y+30,m.width,m.height-90]}})()")

    def picture():
        time.sleep(0.8)      # (the redraw of the paused picture is delayed on purpose, there is no signal for it)
        out = subprocess.run(["import", "-window", "root", "-crop", f"{int(w0)}x{int(h0)}+{int(x0)}+{int(y0)}", "rgb:-"], capture_output=True, check=True).stdout
        return hashlib.md5(out).hexdigest()

    def press(name):
        x, y, w, h, _ = rect(api, W, name)
        click(api, x + w / 2, y + h / 2)
    api.exec(f"{P}.seekTo ? {P}.seekTo(2) : editingWorkspaceLoader.item.timelineEngine.seek(2000); return true;"); idle(api)
    n0, was, first = undo_count(api), desc(), picture()
    fam = lambda: find(api, W, "titleFontFamily", "[o.current, o.entries.length]")  # noqa: E731
    check("the font of the title is recognised", fam()[0] == "Sans" and fam()[1] > 5 and find(api, W, "titleFontStyle", "o.current") == "Bold"
          and find(api, W, "titleFontSize", "o.value") == 36, {"family": fam(), "desc": was})
    few, every = find(api, W, "titleFontFamily", "[o.entries, o.all]")
    check("only the fonts that have the letters of the title", 5 < len(few) <= len(every) and set(few) <= set(every) and "Sans" in few and "Noto Serif Armenian" not in few, {"few": len(few), "all": len(every)})
    press("titleFontFamily"); xd("type", "Serif"); settle(); xd("key", "Down"); settle()
    seen = picture()
    snap("generators_fonts.png")
    check("the arrow keys: the font is on the picture, the title is not changed yet", seen != first and desc() == was and undo_count(api) == n0, {})
    xd("key", "Escape")
    check("Esc: the picture is as it was", picture() == first and desc() == was and undo_count(api) == n0, {})
    press("titleFontFamily"); xd("type", "Serif"); settle(); xd("key", "Down"); settle(); xd("key", "Return"); settle()
    check("Enter takes it, one undo step", "Serif" in desc() and "Bold" in desc() and desc().endswith(" 36") and undo_count(api) == n0 + 1 and picture() == seen, {"desc": desc()})
    call(api, "undo()"); idle(api); settle()
    check("undo", desc() == was, {"desc": desc()})
    call(api, f"selectOnly({title!r})"); api.exec(f"{W}.showTitlePanel(); return true;"); settle()
    press("titleFontStyle"); xd("key", "Up"); settle()
    check("the style, too", picture() != first and desc() == was, {})
    xd("key", "Escape"); settle()
    press("titleFontSizeText"); xd("key", "Up", "Up", "Up", "Up"); settle()
    check("the size with the arrow keys: seen, not taken yet", picture() != first and desc() == was, {})
    xd("key", "Return"); settle()
    check("... taken with Enter", desc() == "Sans Bold 40", {"desc": desc()})
    call(api, "undo()"); idle(api)
    api.exec(f"{P}.selectOnly({title!r}); {W}.showTitlePanel(); return true;"); settle()


def words(api, title):
    """Formatted words, the lines' alignment, and & in a title."""
    params = lambda: json.loads(api.eval(f"JSON.stringify({P}.clipTitleParams({title!r}))"))  # noqa: E731
    look = lambda name: find(api, W, name, "o.on")  # noqa: E731

    def picture():
        time.sleep(0.8)      # (the redraw of the paused picture is delayed on purpose, there is no signal for it)
        out = subprocess.run(["import", "-window", "root", "-crop", "627x352+968+168", "rgb:-"], capture_output=True, check=True).stdout
        return hashlib.md5(out).hexdigest()

    def press(name, fx=0.5):
        x, y, w, h, _ = rect(api, W, name)
        click(api, x + w * fx, y + h / 2)

    def write(text):
        press("titleTextArea"); xd("key", "ctrl+a"); 
        for i, line in enumerate(text.split("\n")):
            if i:
                xd("key", "Return")
            xd("type", "--delay", 15, line)
        settle()
    old = params()
    n0 = undo_count(api)
    write("Tom & Jerry <3")
    a = picture()
    snap("generators_amp.png")
    xd("key", "Escape"); settle()
    b = picture()
    write("Tom   Jerry   "); c = picture()
    check("& and < are drawn, while typing and after it", a == b != c and params()["text"] in ("Tom & Jerry <3",), {"text": params()["text"]})
    write("one two\nthree"); xd("key", "Escape"); settle()
    check("the text is one undo step each", undo_count(api) == n0 + 2 and "spans" not in params(), {"n": undo_count(api) - n0, "p": params()})
    plain = picture()
    # the second word, with the keyboard
    press("titleTextArea"); xd("key", "ctrl+Home"); xd("key", "Right", "Right", "Right", "Right", "shift+Right", "shift+Right", "shift+Right"); settle()
    check("nothing is formatted yet; the font is bold", [look("titleBold"), look("titleItalic")] == [True, False], {})
    press("titleItalic")
    check("Italic for the selected word", params().get("spans") == [{"from": 4, "to": 7, "i": True}] and look("titleItalic") is True, {"spans": params().get("spans")})
    ital = picture()
    check("... on the picture", ital != plain, {})
    xd("key", "ctrl+b"); settle()
    check("Ctrl+B takes the font's bold off the word", params()["spans"] == [{"from": 4, "to": 7, "b": False, "i": True}] and look("titleBold") is False, {"spans": params()["spans"]})
    xd("key", "ctrl+z"); settle()
    check("Ctrl+Z in the field takes the style back, Ctrl+Shift+Z puts it on", params()["spans"] == [{"from": 4, "to": 7, "i": True}] and undo_count(api) == n0 + 3, {"p": params()})
    xd("key", "ctrl+shift+z"); settle()
    press("titleTextArea"); xd("key", "ctrl+Home"); xd("key", "Right", "Right", "Right", "Right", "shift+Right", "shift+Right", "shift+Right"); settle()
    press("titleUnderline")
    api.exec(f"(function(){{{C.FIND} var o=F({W},'titleText'); o.styled('color', '#ff4040', 'Title word colour')}})(); return true;"); settle()
    check("underline and colour", params()["spans"] == [{"from": 4, "to": 7, "b": False, "i": True, "u": True, "color": "#ff4040"}] and picture() != ital, {"spans": params()["spans"]})
    snap("generators_words.png")
    # typing before, in and behind the word
    xd("key", "ctrl+Home"); xd("type", "ab"); settle()
    xd("key", "Escape"); settle()
    check("text typed before it moves the formatted word", params()["text"] == "abone two\nthree" and [(x["from"], x["to"]) for x in params()["spans"]] == [(6, 9)], {"p": params()})
    press("titleTextArea"); xd("key", "ctrl+Home"); xd("key", *["Right"] * 9); xd("type", "XY"); xd("key", "BackSpace"); settle(); xd("key", "Escape"); settle()
    check("typed at its end: the same look", params()["text"] == "abone twoX\nthree" and [(x["from"], x["to"]) for x in params()["spans"]] == [(6, 10)], {"p": params()})
    mid = picture()
    press("titleAlignLeft"); left = picture()
    press("titleAlignRight"); right = picture()
    check("the lines to the left, to the right", len({mid, left, right}) == 3 and params()["line-alignment"] == "right" and look("titleAlignRight") is True, {})
    snap("generators_align.png")
    press("titleAlignCenter")
    check("... and back to the middle", picture() == mid, {})
    n = undo_count(api)
    press("titleTextArea"); xd("key", "ctrl+Home"); press("titleClearFormat")
    check("Clear: no formatting is left", "spans" not in params() and undo_count(api) == n + 1, {"p": params()})
    call(api, "undo()"); idle(api); settle()
    check("undo brings it back", len(params().get("spans", [])) == 1, {"p": params()})
    while undo_count(api) > n0:
        call(api, "undo()"); idle(api)
    settle()
    check("all undone: the old title", params() == old, {"p": params()})
    api.exec(f"{P}.selectOnly({title!r}); {W}.showTitlePanel(); return true;"); settle()


def main():
    from clip_common import connect
    api = connect()
    load(api, "gen", CLIPS)
    api.exec(f"{P}.pixelsPerSecond = 30; return true;"); settle()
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

    tab = lambda: find(api, W, "monitorTabs", "o.currentIndex")  # noqa: E731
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
    check("one undo step; the Clip Monitor stays", undo_count(api) == n0 + 1 and undo_label(api) == "Add clip" and tab() == 0, {"tab": tab(), "label": undo_label(api)})
    title = new[0]["clipId"]
    item = api.eval(f"Backend.projectBinModel.sectionOf({new[0]['sourceItemId']!r})")
    check("its item is in Virtual, as before", item == "virtual", {"section": item})

    # --- the tabs beside the Clip Monitor
    monitor = lambda: api.eval(f"{W}.sourceMonitor.visible")  # noqa: E731
    panel = lambda more="": find(api, W, "titlePanel", "o.visible && o.width > 100" + more)  # noqa: E731
    pick = lambda cid: (api.exec(f"{P}.selectOnly({cid!r}); return true;"), settle())  # noqa: E731
    check("four tabs, the monitor is shown", names("monitorTabs") == ["Clip Monitor", "Transition", "Title", "Transcript"] and monitor() is True, {"tabs": names("monitorTabs")})
    x, y = clip_point(api, title)
    click(api, x, y)
    check("a click on the title selects it, the monitor stays", api.eval(f"{P}.selectedClipId") == title and tab() == 0, {"tab": tab()})
    time.sleep(0.6)     # (not the first half of the double click)
    xd("click", "--repeat", 2, "--delay", 60, 1); settle()
    check("a double click opens its settings", tab() == 2 and panel(" && o.clipMode") is True and monitor() is False, {"tab": tab()})
    wide = find(api, W, "monitorTabs", "[o.width, o.itemAt(0).width + o.itemAt(1).width + o.itemAt(2).width, o.itemAt(2).width]")
    check("the tabs are as wide as their texts", wide[1] < wide[0] * 0.7 and wide[2] < 80, {"bar, tabs, Title": wide})
    check("the scroll bar is shown", find(api, W, "titleScrollBar", "o.visible && o.opacity > 0.9 && o.height > 100") is True, {})
    snap("generators_title_tab.png")
    fonts(api, title)
    words(api, title)
    pick("a")
    check("another clip selected: the monitor is back", tab() == 0 and monitor() is True, {"tab": tab()})
    x, y = clip_point(api, "d")
    xd("mousemove", x, y); settle(); xd("click", "--repeat", 2, "--delay", 60, 1); settle()
    check("a double click on an ordinary clip opens no settings", tab() == 0, {"tab": tab()})
    api.exec(f"{P}.selectTransition ? {P}.selectTransition('b') : ({P}.selectedTransitionId = 'b'); return true;"); settle()
    check("a transition selected: its tab", tab() == 1 and monitor() is False, {"tab": tab()})
    snap("generators_transition_tab.png")
    api.exec(f"{P}.clearTransitionSelection(); return true;"); settle()
    check("... and back", tab() == 0, {"tab": tab()})
    pick(title); api.exec(f"{W}.showTitlePanel(); return true;"); settle()
    was_in = tab()
    api.exec(f"var m = Backend.projectBinModel, f = m.fileItemsForCheck()[0]; {W}.sourceMonitor.openPath(f.itemId, f.path, false); return true;"); settle()
    check("a file opened from the bin: the monitor comes up for it", was_in == 2 and tab() == 0 and monitor() is True, {"before": was_in, "tab": tab()})
    api.exec(f"{P}.selectOnly({title!r}); return true;")
    x, y, w, h, _ = rect(api, W, "clipMonitorCollapseToggle")
    click(api, x + w / 2, y + h / 2)
    shut = panel()
    x, y = clip_point(api, title)
    xd("mousemove", x, y); settle(); xd("click", "--repeat", 2, "--delay", 60, 1); settle()
    check("the place was folded away: a double click opens it", shut is not True and panel() is True and tab() == 2, {"shut": shut, "tab": tab()})
    pick("a")
    call(api, "undo()"); idle(api)

    # --- onto a clip
    rows = lambda: sorted((k["clipId"], k["trackId"], k["startTime"], k["durationSeconds"]) for k in all_clips(api))  # noqa: E731
    n0, before = undo_count(api), rows()
    new = drop("V1", 2.0)
    check("onto a clip, no room beside it: nothing, no message", new == [] and rows() == before and undo_count(api) == n0 and notice(api) == "", {"new": new, "notice": notice(api)})
    push = api.eval(f"{P}.pushEnabled")
    api.exec(f"{P}.setPushEnabled ? {P}.setPushEnabled(true) : ({P}.pushEnabled = true); return true;"); settle()
    new = drop("V1", 2.0)
    check("with Push on the same: nothing is pushed away", push is False and api.eval(f"{P}.pushEnabled") is True and new == [] and rows() == before, {"new": new})
    new = drop("V2", 1.0)
    check("... an empty place takes it", len(new) == 1 and new[0]["trackId"] == "V2" and len(rows()) == len(before) + 1, {"new": new})
    call(api, "undo()"); idle(api)
    api.exec(f"{P}.setPushEnabled ? {P}.setPushEnabled(false) : ({P}.pushEnabled = false); return true;"); settle()
    check("no track was made", tracks() == was, {"tracks": tracks()})

    # a saved title of the Virtual tab opens its settings there, too
    tid = api.eval("Backend.projectBinModel.addTitleItem('Mine', Backend.defaultTitleParams('Mine'))")
    api.exec(f"{W}.revealInBin('{tid}'); return true;"); settle()
    check("a saved title is found in Virtual", find(api, W, "binTabs", "o.section") == "virtual", {})
    api.exec(f"{P}.selectOnly('a'); {W}.showTitlePanel(); return true;"); settle()
    check("its settings in the same tab", tab() == 2 and panel(" && o.binMode") is True, {"tab": tab()})

    cats = api.eval("(function(){" + "function F(o){if(!o)return null; if(o.categories&&o.applyPreset)return o; var c=o.children||[]; for(var i=0;i<c.length;i++){var r=F(c[i]); if(r)return r} return null}"
                    + f" return F({W}).categories.map(function(k){{return k.name}})}})()")
    check("the Effects list has effects only", cats == ["Video Effects", "Audio Effects"], {"categories": cats})
    call(api, "addTitleClip('V2', 0.5, 'Two')"); idle(api)
    two = [k["clipId"] for k in all_clips(api) if k.get("clipKind") == "title"][0]
    api.exec("root.currentWorkspace = 'Effects'; return true;"); settle()
    check("Effects has no title settings", panel() is not True and api.eval(f"{P}.selectedClipId") == two, {})
    snap("generators_effects.png")
    x, y = clip_point(api, two)
    xd("mousemove", x, y); settle(); xd("click", "--repeat", 2, "--delay", 60, 1); settle()
    check("a double click there leads to them", api.eval("root.currentWorkspace") == "Editing" and tab() == 2 and panel(" && o.clipMode") is True, {"tab": tab()})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
