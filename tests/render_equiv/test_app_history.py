#!/usr/bin/env python3
"""Edit menu, History window, History tab, and the history kept after exit.

  1  Edit menu: undo / redo / cutting items, off where they do nothing, keys follow Settings > Keyboard
  2  History window: newest first, jump back and forward to any version with one button
  3  save -> open again: both timelines' histories are back and work; a project file changed by
     something else gets none; the setting off = nothing kept
  4  Project Settings > History: every timeline's steps, date range, search
  5  the recovery copy has its own history files, a normal save removes them
  6  Cache tab: "Undo history" and "Media index" by name, no "Other"; Empty forgets the steps

Run through tests/ui/run_ui_test.sh (via the render_equiv wrapper).
"""
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402

P, S, D, W = T.P, "root.timelineStoreRef", "newProjectWindow", "historyWindow"
check, wait_until = R.check, R.wait_until
FIND = ("function F(o,n){if(!o)return null;if(o.objectName===n)return o;var c=o.data||[];"
        "for(var i=0;i<c.length;i++){var r=F(c[i],n);if(r)return r}"
        "if(o.contentItem){var r2=F(o.contentItem,n);if(r2)return r2}return null}")


def menu(api):
    """{objectName: [enabled, text, checked]} of the Edit menu."""
    return api.eval("(function(){var o={};for(var i=0;i<editMenu.count;i++){var m=editMenu.itemAt(i);"
                    "if(m.objectName)o[m.objectName]=[m.enabled,m.text,m.checked]}return o})()")


def click(api, name):
    api.exec(f"for(var i=0;i<editMenu.count;i++)if(editMenu.itemAt(i).objectName==={json.dumps(name)})"
             "{var m=editMenu.itemAt(i);if(!m.enabled)return false;if(m.checkable)m.toggle();m.triggered();return true}return false;")
    settle()


def bright(api, cid):
    fx = api.eval(f"{P}.clipEffects({json.dumps(cid)})")
    b = [e for e in fx if e["type"] == "brightness"]
    return b[0]["params"]["brightness"] if b else None


def workspace(api, name):
    api.exec(f"root.currentWorkspace = {json.dumps(name)}; return true;")
    settle()


def check_menu(api):
    CUT = ["menuSplit", "menuTrimStart", "menuTrimEnd", "menuSelectAtPlayhead", "menuSplitAll", "menuRipple", "menuRippleAll"]
    m = menu(api)
    check("fresh project: nothing to undo, no clip picked, cutting on",
          not m["menuUndo"][0] and not m["menuRedo"][0] and not m["menuDeleteClip"][0] and all(m[c][0] for c in CUT), m)
    check("the keys are shown", m["menuSplit"][1].endswith("\tS") and m["menuUndo"][1].endswith("\tCtrl+Z")
          and m["menuDeleteClip"][1].endswith("\tDel"), m)
    if os.environ.get("RE_SCREENSHOT"):
        api.exec("editMenu.open(); return true;")
        snap("history_menu.png")
        api.exec("editMenu.close(); return true;")
    api.exec("Backend.shortcuts.setSequences('split', ['Ctrl+K']); return true;")
    check("a key changed in Settings is the one shown", menu(api)["menuSplit"][1].endswith("\tCtrl+K"), menu(api))
    api.exec("Backend.shortcuts.resetAction('split'); return true;")

    n = api.eval(f"{P}.clipsModel.count")
    api.exec(f"{T.E}.seek(1500); return true;")
    api.wait_for(f"Math.abs({T.E}.position - 1500) < 100")
    click(api, "menuSplit")
    m = menu(api)
    check("Split cuts, Undo names it", api.eval(f"{P}.clipsModel.count") > n and m["menuUndo"][0]
          and "Split" in m["menuUndo"][1], m)
    click(api, "menuUndo")
    check("a notice at the top names the step", api.eval("[historyNotice.visible, historyNotice.text]") == [True, "Undo: Split clip"]
          or api.eval("historyNotice.text").startswith("Undo: Split"), {"n": api.eval("[historyNotice.visible, historyNotice.text]")})
    check("Undo from the menu", api.eval(f"{P}.clipsModel.count") == n and menu(api)["menuRedo"][0], menu(api))
    was = api.eval(f"{P}.rippleEditEnabled")
    click(api, "menuRipple")
    a = [api.eval(f"{P}.rippleEditEnabled"), menu(api)["menuRipple"][2]]
    api.exec(f"{P}.rippleEditEnabled = {json.dumps(was)}; return true;")
    check("Ripple Edit toggles and its check mark follows the toolbar",
          a == [not was, not was] and menu(api)["menuRipple"][2] == was, {"after": a, "was": was})

    seen = {}
    for ws in ("Logging", "Render", "Colour", "Effects", "Editing"):
        workspace(api, ws)
        m = menu(api)
        seen[ws] = [m["menuRedo"][0], [m[c][0] for c in CUT], m["menuHistory"][0]]
    check("cutting only where the timeline is shown, undo / redo also in Colour",
          all(seen[w] == [False, [False] * 7, True] for w in ("Logging", "Render"))
          and seen["Colour"] == [True, [False] * 7, True] and all(seen[w] == [True, [True] * 7, True] for w in ("Effects", "Editing")), seen)
    api.exec(f"{P}.undoHistory.clear(); return true;")


def pick(api, pos):
    """Picks version `pos` in the History window and presses the button."""
    api.exec("(function(){" + FIND + f" F({W}.contentItem,'historyList').selectedPos = {pos};"
             f" var b=F({W}.contentItem,'historyRestore'); if(b.enabled)b.clicked()}})(); return true;")
    settle()


def check_window(api):
    for v in (1, 2, 3, 4):
        T.write_fx(api, "c2", v / 10, f"Edit {v}")
    click(api, "menuHistory")
    wait_until(lambda: api.eval(f"{W}.visible") is True, 10, "history window")
    rows = api.eval(f"{W}.rows")
    now = time.time() * 1000
    check("History window: newest first, the start last, times and the current one",
          [r["label"] for r in rows] == ["Edit 4", "Edit 3", "Edit 2", "Edit 1", "Start of the history"]
          and [r["current"] for r in rows] == [True, False, False, False, False]
          and all(now - 120000 < r["ts"] <= now for r in rows[:-1]), {"rows": rows})
    pick(api, 1)
    rows = api.eval(f"{W}.rows")
    check("three steps back at once", bright(api, "c2") == 0.1 and [r["undone"] for r in rows] == [True, True, True, False, False]
          and rows[3]["current"], {"b": bright(api, "c2"), "rows": rows})
    pick(api, 3)
    check("and two forward", bright(api, "c2") == 0.3 and T.labels(api) == [["Edit 1", "Edit 2", "Edit 3"], ["Edit 4"]],
          {"b": bright(api, "c2"), "labels": T.labels(api)})
    pick(api, 0)
    check("the start of the history", bright(api, "c2") is None and T.labels(api)[0] == [], {"labels": T.labels(api)})
    pick(api, 2)
    check("the notice for several steps", api.eval("historyNotice.text") == "Redo: 2 steps", {"n": api.eval("historyNotice.text")})

    # filters: words, who, dates
    r = api.tool("set_track", {"trackId": "A1", "muted": True}, source="ai", client="claude")
    settle()

    def shown():
        return api.eval("(function(){" + FIND + f" return F({W}.contentItem,'historyRows').model.map(function(r){{return r.label}})}})()")

    def flt(js):
        api.exec("(function(){" + FIND + f" var f = F({W}.contentItem,'historyFilter'); {js}}})(); return true;")
        settle()
    everything = shown()
    flt("f.searchField.text = 'edit 1'")
    one = shown()
    flt("F(f,'historyClearFilter').clicked()")
    people = api.eval("(function(){" + FIND + f" return F({W}.contentItem,'historyFilter').people.map(function(p){{return p.name}})}})()")
    flt("var c = F(f,'historyBy'); c.currentIndex = 2; c.activated(2)")
    ai = shown()
    flt("var c = F(f,'historyBy'); c.currentIndex = 1; c.activated(1)")
    you = shown()
    flt(f"F({W}.contentItem,'historyList').selectedPos = 1; F(f,'historyFrom').text = '2100-01-01'")
    none = [shown(), api.eval("(function(){" + FIND + f" return F({W}.contentItem,'historyRestore').enabled}})()")]
    if os.environ.get("RE_SCREENSHOT"):
        flt("f.clear(); f.searchField.text = 'edit'")
        time.sleep(0.3)
        snap("history_filter.png")
    flt("f.clear()")
    check("window filters: words, who made it, dates; a hidden row cannot be restored",
          r["ok"] and one == ["Edit 1"] and people == ["Everyone", "You", "claude"] and len(ai) == 1 and ai[0].startswith("AI: ")
          and you == ["Edit 2", "Edit 1"] and none == [[], False] and shown() == everything and everything[-1] == "Start of the history",
          {"r": r, "one": one, "people": people, "ai": ai, "you": you, "none": none, "all": everything})
    api.exec(f"{P}.undo(); return true;")
    settle()
    for v in (3, 4):            # the redo steps the AI step took away
        T.write_fx(api, "c2", v / 10, f"Edit {v}")
    pick(api, 2)
    workspace(api, "Render")
    off = api.eval("(function(){" + FIND + f" F({W}.contentItem,'historyList').selectedPos = 1; return F({W}.contentItem,'historyRestore').enabled}})()")
    workspace(api, "Editing")
    check("no restore outside the timeline workspaces", off is False, {"enabled": off})
    seen = api.eval("(function(){" + FIND + f" var v = F({W}.contentItem,'historyRows'); return [v.y, v.height, v.contentHeight]}})()")
    check("the rows are visible under a one-line header", seen[0] < 40 and seen[1] >= seen[2] > 100, {"y, height, content": seen})
    if os.environ.get("RE_SCREENSHOT"):
        T.settle()
        api.exec("(function(){" + FIND + f" F({W}.contentItem,'historyList').selectedPos = 1}})(); return true;")
        snap("history_window.png")
    api.exec(f"{W}.close(); return true;")


def snap(name):
    import subprocess
    time.sleep(0.5)
    subprocess.run(["import", "-window", "root", os.path.join(os.environ.get("GCS_TEST_RESULT_DIR", R.WORK), name)],
                   env=dict(os.environ, DISPLAY=os.environ.get("GCS_TEST_DISPLAY", os.environ.get("DISPLAY", ":98"))), check=False)
    print("SCREENSHOT", name)


def reopen(api, path):
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && !loadingDialog.visible && {P}.clipsModel.count > 0)") is True, 90, "reload")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    settle()


def save(api):
    r = api.exec("return root.saveProject();")
    settle()
    return r


def check_kept(api, path, n1, n2):
    hist = os.path.join(os.path.dirname(path), ".cache", "history")
    T.switch(api, "tl2", n2)
    T.write_fx(api, "s2", 0.7, "Other timeline")
    api.exec(f"return {S}.setSettings('tl2', {{width: 320, height: 180, rescale: true}});")
    T.switch(api, "tl1", n1)
    want = T.history(api)
    save(api)
    files = sorted(os.listdir(os.path.join(hist, "saved")))
    check("a save writes one history file per timeline", files == ["tl1.json", "tl2.json"], {"files": files})
    reopen(api, path)
    check("open again: the same steps, times and redo", T.history(api) == want and T.stored(api) == ["tl2"],
          {"want": want, "is": T.history(api), "stored": T.stored(api)})
    settle()
    check("no history warning for an unchanged file", api.eval("historyRefusedDialog.visible") is False, {})
    T.steps(api, "undo", 1)
    a = bright(api, "c2")
    T.steps(api, "redo", 3)
    check("undo and redo work on them", a == 0.1 and bright(api, "c2") == 0.4, {"undo": a, "redo": bright(api, "c2")})
    T.switch(api, "tl2", n2)
    T.wait_canvas(api, 320, 180)
    T.steps(api, "undo", 1)
    c = T.wait_canvas(api, R.W, R.H)
    T.steps(api, "undo", 1)
    check("also on the other timeline, with its size change", c[:2] == [R.W, R.H] and bright(api, "s2") is None, {"canvas": c})

    # the History tab
    reopen(api, path)
    api.exec(f"{D}.isNewProject = false; {D}.initialTab = 4; {D}.show(); return true;")
    wait_until(lambda: api.eval(f"{D}.visible") is True, 10, "project settings")
    settle()

    def tab(expr):
        return api.eval("(function(){" + FIND + f" var t = F({D}.contentItem,'historyTab'); return {expr}}})()")

    def field(name, text):
        api.exec("(function(){" + FIND + f" F({D}.contentItem,'{name}').text = {json.dumps(text)}}})(); return true;")

    rows = tab("t.rows")
    check("History tab: the steps of every timeline with its name, newest first",
          [(r["label"], r["timeline"]) for r in rows][:2] == [("Change timeline size", "Short"), ("Other timeline", "Short")]
          and len(rows) == 6 and [r["ts"] for r in rows] == sorted((r["ts"] for r in rows), reverse=True), {"rows": rows})
    if os.environ.get("RE_SCREENSHOT"):
        snap("history_tab.png")
    field("historySearch", "short size")
    s1 = [r["label"] for r in tab("t.rows")]
    field("historySearch", "")
    day = time.strftime("%Y-%m-%d", time.localtime(rows[0]["ts"] / 1000))
    got = []
    for a, b in ((day, day), ("2100-01-01", ""), ("", "2000-01-01"), ("2026-02-31", "")):
        field("historyFrom", a)
        field("historyTo", b)
        got.append(len(tab("t.rows")))
    field("historyFrom", "")
    field("historyTo", "")
    check("search and date range (an impossible date does not filter)", s1 == ["Change timeline size"] and got == [6, 0, 0, 6],
          {"search": s1, "ranges": got})

    # cache tab
    CM = "Backend.cacheManager"
    api.exec(f"{D}.setTab(3); {CM}.refreshCacheUsage(); return true;")
    wait_until(lambda: api.eval(f"{CM}.cacheUsageBusy") is False, 20, "usage")
    settle()
    u = {e["kind"]: e for e in api.eval(f"{CM}.cacheUsage")}
    size = sum(os.path.getsize(os.path.join(hist, "saved", f)) for f in files)
    check("Cache tab: Undo history and Media index by name",
          u["history"]["label"] == "Undo history" and u["history"]["bytes"] == size and size > 0
          and u["file:cache_registry.json"]["label"] == "Media index" and not u["file:cache_registry.json"]["deletable"]
          and u["file:cache_registry.json"]["bytes"] > 0, u)
    total = sum(e["bytes"] for e in u.values())
    disk = sum(os.path.getsize(os.path.join(d, f)) for d, _s, fs in os.walk(os.path.join(os.path.dirname(path), ".cache")) for f in fs)
    check("the named parts are the whole cache folder", total == disk, {"parts": total, "disk": disk})
    if os.environ.get("RE_SCREENSHOT"):
        snap("history_cache.png")
    api.exec("(function(){" + FIND + f" F({D}.contentItem,'cacheTab').doEmpty('history','')}})(); return true;")
    settle()
    check("Empty forgets the steps, in the files and in the open project",
          os.listdir(hist) == [] and T.labels(api) == [[], []] and T.stored(api) == [], {"files": os.listdir(hist), "labels": T.labels(api)})
    api.exec(f"{D}.close(); return true;")
    settle()

    # the recovery copy
    T.write_fx(api, "c2", 0.55, "Not saved")
    wait_until(lambda: api.eval("root.autosaveBaselineValid && !root.autosaveBusy()") is True, 30, "autosave possible")
    api.exec("root.autosaveTick(); return true;")
    auto = os.listdir(os.path.join(hist, "autosave")) if os.path.isdir(os.path.join(hist, "autosave")) else []
    save(api)
    left = os.listdir(os.path.join(hist, "autosave"))
    check("the recovery copy has its history, a save removes it", auto == ["tl1.json"] and left == []
          and os.listdir(os.path.join(hist, "saved")) == ["tl1.json"], {"autosave": auto, "left": left})

    # the project file was changed by something else
    with open(path) as f:
        d = json.load(f)
    d["timelines"]["items"][0]["state"]["clips"][1]["durationSeconds"] = 3.5
    with open(path, "w") as f:
        json.dump(d, f)
    reopen(api, path)
    check("a file changed by something else gets no history", T.labels(api) == [[], []], {"labels": T.labels(api)})
    wait_until(lambda: api.eval("historyRefusedDialog.opened") is True, 10, "the warning")
    if os.environ.get("RE_SCREENSHOT"):
        snap("history_refused.png")
    names = api.eval("historyRefusedDialog.names")
    api.exec("historyRefusedDialog.close(); return true;")
    wait_until(lambda: api.eval("historyRefusedDialog.visible") is False, 10, "the warning to close")
    settle()
    check("... and a warning names the timeline, once", names == ["Timeline 1"] and api.eval("historyRefusedDialog.visible") is False,
          {"names": names})
    save(api)
    reopen(api, path)
    settle()
    check("saved again: no warning at the next opening", api.eval("historyRefusedDialog.visible") is False, {})

    # setting off
    T.write_fx(api, "c2", 0.25, "Forgotten")
    api.exec("Backend.setSetting('history/keepAfterExit', false); return true;")
    save(api)
    gone = os.listdir(os.path.join(hist, "saved"))
    here = T.labels(api)[0]
    reopen(api, path)
    check("setting off: no file, nothing after opening again, the running session keeps its steps",
          gone == [] and here == ["Forgotten"] and T.labels(api) == [[], []], {"files": gone, "before": here, "after": T.labels(api)})
    api.exec("Backend.setSetting('history/keepAfterExit', true); return true;")


def main():
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.5)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    path, n1, n2 = T.load_fixture(api, "hist")
    check_menu(api)
    check_window(api)
    check_kept(api, path, n1, n2)
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
