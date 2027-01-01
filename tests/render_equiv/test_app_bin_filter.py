#!/usr/bin/env python3
"""The filter above the Project Bin's list.

  1  words in the names: capitals and accents do not matter, all words, folders of what is
     left open by themselves and are as before afterwards; a folder's own name
  2  the switches Transcript, Effects, Grade, Used, Not used, together with the words
  3  the words in what is said in the files
  4  a new file, a change on the timeline; reveal of a hidden file clears it; Virtual tab
  5  the same in Logging, on its own
  6  the list of cameras

Run through run_app.sh, see tests/manifest.py ("bin-filter").
"""
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, P, R, T, all_clips, check, clear_notice, clip_point, idle, notice, undo_count, undo_label, wait_until, call, load  # noqa: E402
from test_app_clip_monitor import P, R, T, check, find, idle, rect, settle, snap, wait_until, xd  # noqa: E402

J = json.dumps
W = "editingWorkspaceLoader.item"
L = "loggingWorkspaceLoader.item"
M = "Backend.projectBinModel"
SRT = "1\n00:00:01,000 --> 00:00:02,500\n{}\n\n2\n00:00:04,000 --> 00:00:06,000\n{}\n"


def main():
    from clip_common import connect
    api = connect()
    c = T.clip
    load(api, "bf", [c("a", "V1", "bars.mp4", 0.0, 4.0), c("b", "V1", "full.mp4", 5.0, 4.0)])
    settle()
    first = os.path.join(R.WORK, "Hegyi séta.mp4")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=25:duration=8", "-f", "lavfi", "-i", "sine=300:duration=8",
                    "-af", "volume=0.01", "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", "-c:a", "aac", first], check=True)
    names = ["Hegyi séta.mp4", "Hegyi tó.mp4", "Város este.mp4"]
    folder = api.eval(f"{M}.addFolder('Nyaralás', '')")

    def add(name, parent):
        path = os.path.join(R.WORK, name)
        if path != first:
            subprocess.run(["cp", first, path], check=True)
        api.exec(f"{M}.addFile({J(path)}, {J(parent)}); return true;")
        wait_until(lambda: api.eval(f"{M}.itemHasAudio({M}.itemIdForPath({J(path)}))") is True, 30, "import")
        return path
    paths = [add(n, folder) for n in names]
    api.exec(f"Backend.setItemExpanded('editing', {J(folder)}, false); return true;")
    for p, said in ((paths[0], ("Jó reggelt", "Itt a PATAK")), (paths[2], ("Szép este", "van a hídnál"))):
        open(p + ".srt", "w").write(SRT.format(*said))
        api.exec(f"root.transcripts.loadSubtitles({J(p)}, {J(p + '.srt')}); return true;")
    settle()

    def shown(root=W, tabs="binTabs"):
        """the names of the rows that are drawn, from the top"""
        return api.eval("(function(){function G(o){if(!o)return null;if(o.objectName===" + J(tabs) + ")return o;var c=o.children||[];"
                        "for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}"
                        f"var t=G({root}),v=t.tree,out=[];for(var r=0;r<v.rows;r++)out.push(t.binModel.data(v.modelIndex(0,r),ProjectBinModel.NameRole));return out}})()")

    def press(name, root=W):
        x, y, w, h, vis = rect(api, root, name)
        assert vis, name + " is not visible"
        xd("mousemove", "--sync", int(x + w / 2), int(y + h / 2)); xd("click", 1); settle()

    def words(text, root=W):
        press("binFilterField", root); xd("key", "ctrl+a"); xd("key", "BackSpace")
        if text:
            xd("type", "--delay", 15, text)

    def expect(what, wanted, root=W, tabs="binTabs"):
        try:
            wait_until(lambda: sorted(shown(root, tabs)) == sorted(wanted), 6, what)
        except Exception:
            pass
        check(what, sorted(shown(root, tabs)) == sorted(wanted), {"shown": shown(root, tabs), "wanted": wanted})
    F = "Nyaralás"
    before = shown()
    check("the folder is closed at first", F in before and names[0] not in before, {"shown": before})
    words("HEGYI seta")
    expect("names: all words, without capitals and accents; the folder opens", [F, names[0]])
    snap("bin_filter.png")
    words("hegyi")
    expect("one word: both files", [F, names[0], names[1]])
    words("nyaralas")
    expect("a folder's name: all that is in it", [F] + names)
    words("qqqq")
    expect("nothing matches", [])
    press("binFilterClear")
    expect("cleared: as before, the folder closed again", before)

    press("binFilter_text")
    expect("Transcript", [F, names[0], names[2]])
    words("este")
    expect("... and a word", [F, names[2]])
    words("")
    press("binFilter_text")
    expect("switched off", before)
    press("binFilter_used")
    expect("Used", ["bars.mp4", "full.mp4"])
    press("binFilter_unused")
    got = shown()
    check("Not used (Used goes off)", "bars.mp4" not in got and set(names) <= set(got) and find(api, W, "binFilter_used", "o.lit") is False, {"shown": got})
    press("binFilter_unused")
    # an object on one of the videos
    file = api.eval("(function() { var f = Backend.projectBinModel.fileItemsForCheck().find(function(f) { return f.path.indexOf('bars.mp4') >= 0 }); return Speech.plainPath(f.path) })()")
    press("binFilter_objects")
    none = shown()
    made = api.eval(f"root.objects.add({json.dumps(file)})")
    wait_until(lambda: "bars.mp4" in shown(), 10, "the video with an object")
    check("Objects: only the videos that have one, at once when one is made", "bars.mp4" not in none and [n for n in shown() if n.endswith(".mp4")] == ["bars.mp4"], {"before": none, "shown": shown()})
    snap("bin_filter_objects.png")
    api.exec(f"root.objects.remove({json.dumps(file)}, {json.dumps(made)}); return true;")
    wait_until(lambda: "bars.mp4" not in shown(), 10, "the object is gone")
    press("binFilter_objects")
    press("binFilter_fx")
    expect("Effects: none yet", [])
    api.exec(f"{P}.setClipEffects('a', [{{id:'e1', type:'gamma', enabled:true, params:{{gamma:1.2}}}}]); return true;"); idle(api)
    expect("an effect on a clip: its file comes", ["bars.mp4"])
    press("binFilter_grade")
    expect("Effects and Grade together", [])
    press("binFilterClear")
    expect("all switches off with x", before)

    # what recorded it, as the file itself says
    shot = os.path.join(R.WORK, "út.mp4")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", first, "-c", "copy", "-movflags", "use_metadata_tags", "-metadata", "model=DJI Osmo Action", shot], check=True)
    api.exec(f"{M}.addFile({J(shot)}, {J(folder)}); return true;")
    wait_until(lambda: api.eval(f"{M}.itemHasAudio({M}.itemIdForPath({J(shot)}))") is True, 30, "import")
    words("osmo action")
    expect("a camera's name is no name of a file", [])
    words("")
    # the list of cameras: a box for each, all ticked at first
    press("binCameras")
    names_ = lambda: find(api, W, "binFilter", "o.cameras.map(function(c){return c.name})")  # noqa: E731
    wait_until(lambda: "DJI Osmo Action" in (names_() or []), 10, "the camera in the list")
    label = lambda: find(api, W, "binCamerasText", "o.text")  # noqa: E731
    check("the cameras of the bin are listed, those not known last; all are ticked", names_() == ["DJI Osmo Action", ""] and label() == "All cameras", {"names": names_(), "label": label()})
    snap("bin_filter_cameras.png")
    press("binCamera_", "Overlay.overlay")
    expect("the others unticked: only this camera's recordings", [F, "út.mp4"])
    check("the closed list says which", label() == "DJI Osmo Action", {"label": label()})
    xd("key", "Escape"); settle()
    press("binCamerasAll")
    check("All: everything is shown again", set(before) <= set(shown()) and label() == "All cameras", {"shown": shown()})
    press("binCamerasAll")
    expect("None: no recording", [])
    press("binCamera_DJI Osmo Action", "Overlay.overlay")
    expect("... and one of them ticked", [F, "út.mp4"])
    xd("key", "Escape"); settle()
    press("binFilterClear")
    words("")
    shot_id = api.eval(f"{M}.itemIdForPath({J(shot)})")
    rows = api.eval(f"{W}.sourceMonitor.binRows({J(shot_id)}).filter(function(r){{return r.l === 'Camera:'}}).map(function(r){{return r.v}})")
    check("Clip Information: the camera", rows == ["DJI Osmo Action"], {"rows": rows})
    api.exec(f"{M}.removeItem({J(shot_id)}); return true;"); settle()

    press("binFilterSaid")
    words("patak")
    expect("a word that is said", [F, names[0]])
    words("hidnal szep")
    expect("two words from two lines of the file", [F, names[2]])
    late = add("Patak új.mp4", folder)
    open(late + ".srt", "w").write(SRT.format("hídnál", "szép idő"))
    api.exec(f"root.transcripts.loadSubtitles({J(late)}, {J(late + '.srt')}); return true;")
    expect("a file that gets its text now", [F, names[2], "Patak új.mp4"])
    snap("bin_filter_said.png")

    api.exec(f"{W}.revealInBin({M}.itemIdForPath({J(paths[1])})); return true;"); settle()
    wait_until(lambda: names[1] in shown(), 6, "revealed")
    check("a hidden file that is revealed clears the filter", find(api, W, "binFilterField", "o.text") == "" and api.eval(f"Backend.selectedProjectBinItemId === {M}.itemIdForPath({J(paths[1])})") is True, {"shown": shown()})

    press("binFilterSaid")
    press("binTabVirtual")
    press("binFilter_fx")
    try:
        wait_until(lambda: "bars.mp4" in shown(), 6, "its folders open")
    except Exception:
        pass
    got = shown()
    check("Virtual: only the clip with the effect", "bars.mp4" in got and "full.mp4" not in got, {"shown": got})
    press("binTabTimelines")
    check("Timelines: the switches do not count and are away", shown() == ["Timeline 1", "Short"] and rect(api, W, "binFilter_fx")[4] is False, {"shown": shown()})
    press("binTabFiles")
    press("binFilterClear")

    words("tó")
    expect("ő, ó typed with accents", [F, names[1]])
    api.exec("root.currentWorkspace = 'Logging'; return true;")
    wait_until(lambda: api.eval(f"!!({L} && {L}.visible)") is True, 30, "Logging")
    settle()
    check("Logging has its own", find(api, L, "binFilterField", "o.text") == "", {})
    words("varos", L)
    expect("... which works as well", [F, names[2]], L, "loggingBinTabs")
    snap("bin_filter_logging.png")
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
