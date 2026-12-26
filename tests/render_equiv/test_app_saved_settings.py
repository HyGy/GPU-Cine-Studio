#!/usr/bin/env python3
"""Settings after a restart: the file gives them back as text (run_app.sh puts them there before the start)."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_app_clip_monitor as C  # noqa: E402
from test_app_clip_monitor import P, R, T, GcsApi, check, settle, wait_until  # noqa: E402


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    got = api.eval("[Backend.getSetting('colour/paletteHeight', 0), Backend.getSetting('proxy/defaultEnabled', true),"
                   " Backend.getSetting('colour/nothing', 5), Backend.getSetting('colour/middlePalette', 'curves')]")
    check("a number is a number, false is false, text is text", got == [310, False, 5, "key"], {"got": got})
    T.load_fixture(api, "saved")
    settle()
    api.exec("root.currentWorkspace = 'Colour'; return true;")
    settle()
    row = (f"(function(){{{C.FIND} var l = editingWorkspaceLoader.item.colourLayout, n = F(l, 'nodeInspector');"
           " return [n.height, n.parent.height, F(l, 'colourMonitorSlot').height, l.height]})()")
    wait_until(lambda: api.eval(row)[0] > 0, 10, "the Colour page")
    h = api.eval(row)
    check("the Colour page opens with the height the user left", abs(h[0] - 310) <= 1, {"palette, its row, monitor, page": h})
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()
    api.exec("root.currentWorkspace = 'Colour'; return true;"); settle()
    check("... and again after another page", abs(api.eval(row)[0] - 310) <= 1, {"h": api.eval(row)})

    # ---- Settings > Playback: the preview buffer
    E = "root.timelineEngineRef"
    n = api.eval(f"[256, 640, 0].map(function(mb) {{ return [{E}.pictureBuffer(3840, 1640, mb), {E}.pictureBuffer(640, 360, mb)] }})")
    check("a buffer in MB is fewer pictures on a big canvas, 0 is by time", n == [[10, 60], [26, 60], [0, 0]], {"n": n})

    def played():
        api.exec(f"{E}.play(); return true;")
        got = api.eval(f"{E}.pictureBufferInUseForTests()")
        api.exec(f"{E}.pause(); return true;"); settle()
        return got
    find = ("(function(){function F(n,o){if(!n)return null;if(n.objectName===o)return n;var k=n.children||[];for(var i=0;i<k.length;i++){var r=F(k[i],o);if(r)return r}"
            "return n.contentItem&&n.contentItem!==n?F(n.contentItem,o):null} return %s})()")
    combo, text = "F(settingsWindow.contentItem,'pictureBufferCombo')", "F(settingsWindow.contentItem,'pictureBufferText')"
    check("the saved size is chosen in Settings and used", api.eval(find % (combo + ".currentIndex")) == 2 and played() == 0, {})
    api.exec("settingsWindow.show(); return true;"); settle()
    was = api.eval(find % (text + ".text"))
    api.eval(find % f"(function(c){{c.currentIndex = 1; c.activated(1); return 1}})({combo})"); settle()
    now = played()
    check("another size works from the next Play", now == 60 and api.eval(f"{E}.pictureBufferMb()") == 640, {"in use": now})
    check("the page tells what it is on this timeline", "(640x360): 50 pictures, 2.0 s, 44 MB" in was, {"text": was})
    # (a page has its size once it is shown)
    api.eval(find % f"(function(p){{while (p.parent && p.parent.currentIndex === undefined) p = p.parent; var k = p.parent.children;"
                    f" for (var i = 0; i < k.length; i++) if (k[i] === p) p.parent.currentIndex = i; return 1}})({combo})"); settle()
    w = api.eval(find % f"(function(t){{return [t.width, t.parent.width]}})({text})")
    check("nothing on the page is wider than the page", 0 < w[0] <= w[1] + 0.5 and w[1] > 300, {"text, page": w})
    api.exec("settingsWindow.hide(); return true;")
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
