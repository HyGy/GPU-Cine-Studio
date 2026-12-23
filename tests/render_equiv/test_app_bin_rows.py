#!/usr/bin/env python3
"""Every item of the project bin has a drawn row, also when files are added
while the Editing page is just being loaded / shown.

    RE_TEST_SCRIPT=.../test_app_bin_rows.py tests/render_equiv/run_app.sh x
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_render as R  # noqa: E402
from gcs_api import GcsApi  # noqa: E402

check, WORK = R.check, R.WORK
ROUNDS = int(os.environ.get("GCS_BIN_ROUNDS", "6"))
FIND = """
    function tree(o) {
        if (o.columnWidthProvider !== undefined && o.ensureGroupsExpanded) return o;
        for (var i = 0; o.children && i < o.children.length; i++) { var r = tree(o.children[i]); if (r) return r; }
        return null;
    }
    var t = tree(editingWorkspaceLoader.item);
"""
STATE = FIND + """
    var names = [];
    for (var i = 0; i < t.contentItem.children.length; i++) {
        var d = t.contentItem.children[i];
        if (d.itemName !== undefined && d.visible && d.height > 0) names.push([Math.round(d.y), d.itemName]);
    }
    names.sort(function(a, b) { return a[0] - b[0]; });
    return {rows: t.rows, drawn: names.map(function(n) { return n[1]; }), h: t.contentHeight};
"""


def main():
    api = GcsApi(timeout=60)
    d = os.path.join(WORK, "bin")
    os.makedirs(d, exist_ok=True)
    files = []
    for n in ("one.wav", "two.wav", "three.wav"):
        p = os.path.join(d, n)
        os.system(f"ffmpeg -v error -y -f lavfi -i anullsrc=r=8000:cl=mono -t 0.2 '{p}'")
        files.append(p)
    bad = []
    for r in range(ROUNDS):
        api.exec(f"""
            root.quitConfirmed = true;
            root.unloadPage(editingWorkspaceLoader); editingWorkspaceLoader.asynchronous = true; editingWorkspaceLoader.active = true;
            Backend.setSetting("project/fileName", "bin.gpucs"); Backend.setSetting("project/location", {json.dumps(d)});
            Backend.setSetting("project/name", "bin");
            newProjectWindow.isNewProject = true; newProjectWindow.accepted(); return true;""")
        add = "".join(f"Backend.projectBinModel.addFile('file://{p}');" for p in files)
        if r % 3 == 0:      # before the page is there
            api.exec(add + "root.currentWorkspace = 'Editing'; return true;")
        elif r % 3 == 1:    # one by one, the page appears in between
            for i, p in enumerate(files):
                api.exec(f"Backend.projectBinModel.addFile('file://{p}'); if ({i} === 1) root.currentWorkspace = 'Editing'; return true;")
        else:               # on a visible, just loaded page
            api.exec("root.currentWorkspace = 'Editing'; return true;")
            api.wait_for("!!editingWorkspaceLoader.item", 30)
            api.exec(add + "return true;")
        api.wait_for("!!editingWorkspaceLoader.item && root.timelineStoreRef.order.length === 1", 30)
        api.settle(delayed=True)
        s = api.exec(STATE)
        want = {os.path.basename(p) for p in files}
        if not want <= set(s["drawn"]):
            bad.append({"round": r, **s})
            print(json.dumps(bad[-1]), flush=True)
    check("every bin item has a drawn row", not bad, {"rounds": ROUNDS, "bad": len(bad)})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
