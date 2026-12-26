#!/usr/bin/env python3
"""MCP tools create_bin_folder and move_bin_items, and what the bin, the clips and the saved project have after them."""
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402
import audio_fixture  # noqa: E402
import schema_check  # noqa: E402
from read_fixture import _clip, _project, _track  # noqa: E402

FAILS, PASSES, SCHEMAS = [], [0], {}
P = "root.timelinePanelRef"
STUB = os.path.join(HERE, "..", "render_equiv", "speech_stub.py")


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def main():
    d = tempfile.mkdtemp(prefix="binf.", dir=RUN_DIR)
    audio_fixture.media(d)
    I = audio_fixture.ITEMS
    clips = [_clip(d, I, "p", "V1", "mute.mp4", 0.0, 6.0, 0.0), _clip(d, I, "t", "A1", "tone.wav", 1.0, 12.0, 0.0)]
    prj = os.path.join(d, "binf.gpucs")
    with open(prj, "w") as f:
        json.dump(_project(d, "binf", "25.00", audio_fixture._bin(d, ["tone.wav", "tone440.wav", "loud.wav", "mute.mp4"]), clips, [_track("V1", "video"), _track("A1", "audio")]), f)
    mcp_env.remove_autosaves(d)
    E = Instance("R").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_binf_relay.stderr.log"))
    tone, t440, loud, mute = (I[n] for n in ("tone.wav", "tone440.wav", "loud.wav", "mute.mp4"))
    B = "Backend.projectBinModel"

    def call(name, /, **args):
        r, e, _ = c.call_tool(name, args)
        if not e:
            probs = schema_check.validate(SCHEMAS[name]["outputSchema"], r)
            if probs:
                check(False, f"{name}: result against its schema {probs[:3]}")
        return r, e

    def tree():
        """id -> (id of its folder, name) in the bin's order"""
        return {x["itemId"]: (x["parentId"], x["name"]) for x in call("list_bin_items")[0]["items"]}

    def refused(code, name, /, **args):
        before = E.eval(f"{B}.toJson()")
        r, e = call(name, **args)
        check(e and r["error"]["code"] == code and E.eval(f"{B}.toJson()") == before, f"{name} {args}: {code}, nothing changed ({r})")
        return r

    try:
        c.initialize(name="test-binf")
        SCHEMAS.update({t["name"]: t for t in c.list_tools()})
        E.load_project(prj, len(clips))
        E.settle()
        timeline = E.eval(f"{P}.serializeTimelineState()")
        files = f"{B}.parentFolderId"

        # ---- folders
        a, e = call("create_bin_folder", name="  Sound ")
        check(not e and a["name"] == "Sound" and a["parentId"] is None and a["undoable"] is False
              and E.eval(f"{B}.data({B}.indexFromItemId('{a['itemId']}'), Qt.DisplayRole)") is not None, f"an empty folder at the top ({a})")
        A = a["itemId"]
        b, e = call("create_bin_folder", name="Music", parentId=A)
        check(not e and b["parentId"] == A and tree()[b["itemId"]][0] == A, f"a folder in a folder ({b})")
        M = b["itemId"]
        r = refused("conflict", "create_bin_folder", name="Sound")
        check(r["error"]["details"]["itemId"] == A, "... with the id of the one that is there")
        check(not call("create_bin_folder", name="Sound", parentId=M)[1], "the same name somewhere else is fine")
        refused("invalid_argument", "create_bin_folder", name="  ")
        refused("invalid_argument", "create_bin_folder", name="x", parentId=tone)
        refused("not_found", "create_bin_folder", name="x", parentId="folder_nope")
        refused("invalid_argument", "create_bin_folder", name="x", parentId="__virtual__")

        # ---- moving
        r, e = call("move_bin_items", itemIds=[t440, tone], folderId=M)
        check(not e and r["moved"] == 2 and [x["itemId"] for x in r["items"]] == [t440, tone] and all(x["fromFolderId"] is None for x in r["items"]),
              f"two files into a folder, with where they were ({r})")
        t = tree()
        check(t[tone][0] == M and t[t440][0] == M and [k for k in t if k in (tone, t440)] == [t440, tone], f"... there, in the order given ({t})")
        check(r["undoable"] is True, "... which can be undone")
        u, e = call("undo")
        check(not e and tree()[tone][0] is None and tree()[t440][0] is None, f"undo: both back where they were ({u})")
        u, e = call("redo")
        check(not e and tree() == t, f"redo: there again ({u})")
        r, e = call("move_bin_items", itemIds=[tone], folderId=M)
        check(not e and r["applied"] is False and r["moved"] == 0, "already there: nothing to do")
        r, e = call("move_bin_items", itemIds=[M, tone, loud])
        t = tree()
        check(not e and [x["itemId"] for x in r["items"]] == [M] and r["items"][0]["fromFolderId"] == A and t[tone][0] == M,
              f"a folder to the top takes along what is in it; loud.wav was at the top ({r})")
        refused("invalid_argument", "move_bin_items", itemIds=[loud, M], folderId=M)
        call("move_bin_items", itemIds=[A], folderId=M)
        refused("invalid_argument", "move_bin_items", itemIds=[loud, M], folderId=A)
        refused("not_found", "move_bin_items", itemIds=[loud, "item_nope"], folderId=A)
        refused("invalid_argument", "move_bin_items", itemIds=["__filesystem__"], folderId=A)
        refused("invalid_argument", "move_bin_items", itemIds=[loud], folderId=mute)
        refused("conflict", "move_bin_items", itemIds=[loud], folderId=A, expectedRevision=99999)

        # ---- what hangs on the items
        check(E.eval(f"{P}.serializeTimelineState()") == timeline, "the timeline is as it was")
        g, _ = call("get_clip", clipId="t")
        r, e = call("remove_bin_items", itemIds=[M])
        check(e and r["error"]["details"]["reason"] == "in_use", "the clip still knows its file: the folder cannot be removed")
        check(E.eval(f"{B}.itemHasAudio('{tone}')") is True, "metadata kept")
        before = tree()
        js = E.eval(f"{B}.toJson()")
        E.exec(f"{B}.loadFromJson({json.dumps(js)}); return true;")
        E.settle()
        check(tree() == before and before[A][0] == M, "saved and read back the same")
        r, e = call("move_bin_items", itemIds=[t440])
        check(not e and tree()[t440][0] is None, "a file back to the top")
        # the panel's list follows: as many rows as the tree has open, the file on the last one
        tv = ("(function(){function F(n){if(!n)return null;if(n.treeRowCount)return n;var k=n.children||[];for(var i=0;i<k.length;i++){var r=F(k[i]);if(r)return r}"
              "return n.contentItem&&n.contentItem!==n?F(n.contentItem):null} var t=F(root.contentItem);"
              f"return [t.rows, t.treeRowCount(), t.rowAtIndex(t.model.indexFromItemId('{t440}'))]}})()")
        wait_until(lambda: len(set(E.eval(tv)[:2])) == 1, 10, "the panel's rows")
        v = E.eval(tv)
        check(v[2] == v[0] - 1, f"the Project Bin panel shows the moved file as its last row ({v})")
        E.settle()
        subprocess.run(["import", "-window", "root", os.path.join(OUT_DIR, "bin_folders.png")], env={**os.environ, "DISPLAY": mcp_env.DISPLAY}, timeout=20)
        with open(os.path.join(os.environ["XDG_CONFIG_HOME"], "gpu-cine-studio", "operation_log.txt"), errors="replace") as f:
            found = f.read()
        check("mcp_move_bin_items" in found and "mcp_create_bin_folder" in found, "both in the operation log")
    finally:
        if E.proc.poll() is None:
            E.kill()
    log(f"{PASSES[0]} passed, {len(FAILS)} failed")
    for f in FAILS:
        log(f"FAIL: {f}")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
