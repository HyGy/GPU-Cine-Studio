#!/usr/bin/env python3
"""MCP multiple-timeline tools (plan_timeline_impl_A.md "A" round):
list_timelines, switch_timeline, create_timeline (empty and duplicateOf),
rename_timeline, delete_timeline, plus the error messages.

Run: tests/mcp/run_mcp_test.sh test_mcp_timelines.py

Everything goes through the stdio relay (`gpu-cine-studio --mcp`) with typed
JSON arguments:
  1  list_timelines on a fresh (single-timeline) project
  2  create_timeline (empty) -> active, 0 clips
  3  create_timeline {duplicateOf} -> same clip count, fresh clip ids
  4  switch_timeline back and forth; get_timeline reports timelineId/name
  5  rename_timeline (and empty-name refusal)
  6  delete_timeline; the last timeline cannot be deleted
  7  unknown timelineId -> not_found naming the known ids
"""
import json
import os
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402
import edits_fixture  # noqa: E402

FAILS = []
PASSES = [0]
P = "root.timelinePanelRef"
ENG = "root.timelineEngineRef"


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def err_code(data):
    return (data or {}).get("error", {}).get("code")


def err_msg(data):
    return (data or {}).get("error", {}).get("message", "")


def call(c, name, args=None):
    data, is_err, _ = c.call_tool(name, args if args is not None else {}, timeout=30.0)
    return data, is_err


def tl(c):
    """list_timelines -> (data, is_err)."""
    return call(c, "list_timelines")


def engine_idle(inst):
    wait_until(lambda: inst.eval(f"{ENG} && {ENG}.commitStats().inFlight === false && !{ENG}.isSeeking()"),
               30, "engine idle")


def clip_ids(inst):
    return inst.eval(f"(function(){{var m={P}.clipsModel;var r=[];for(var i=0;i<m.count;i++)r.push(m.get(i).clipId);return r;}})()")


def main():
    fx_dir = tempfile.mkdtemp(prefix="tl.", dir=RUN_DIR)
    p24, _ = edits_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    E = Instance("T").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(),
                       stderr_path=os.path.join(OUT_DIR, "mcp_timelines_relay.stderr.log"))
    try:
        c.initialize(name="claude-code")
        E.load_project(p24, 4)
        time.sleep(0.5)
        engine_idle(E)

        # 1. list_timelines on the single-timeline fixture
        data, is_err = tl(c)
        check(not is_err and data["timelines"][0]["id"] == "tl1"
              and data["timelines"][0]["name"] == "Timeline 1"
              and data["timelines"][0]["active"] is True
              and data["timelines"][0]["clipCount"] == 4,
              f"list_timelines: single active timeline, 4 clips ({data})")
        t0 = data["timelines"][0] if not is_err else {}
        live = E.eval("[String(Backend.getSetting('project/width','')), String(Backend.getSetting('project/fitScaling',''))]")
        check(isinstance(t0.get("trackCounts", {}).get("video"), int) and isinstance(t0.get("trackCounts", {}).get("audio"), int)
              and str(t0.get("settings", {}).get("width")) == live[0]
              and t0.get("settings", {}).get("fit", {}).get("scaling") == live[1],
              f"list_timelines: per-timeline settings (profile + fit) and trackCounts ({t0}, live {live})")

        # 2. create empty
        data, is_err = call(c, "create_timeline", {})
        check(not is_err and data["ok"] and data["id"] == "tl2" and data["name"] == "Timeline 2",
              f"create_timeline empty -> tl2 ({data})")
        E.exec('root.timelineStoreRef.switchTo("tl1", null); return true;')
        time.sleep(0.3)
        data, is_err = tl(c)
        ids = [t["id"] for t in data["timelines"]]
        check(not is_err and ids == ["tl1", "tl2"], f"two timelines after create ({ids})")

        # 3. create by duplicate
        data, is_err = call(c, "create_timeline", {"name": "Copy", "duplicateOf": "tl1"})
        check(not is_err and data["ok"] and data["name"] == "Copy" and data["id"] == "tl3",
              f"create_timeline duplicate -> tl3 Copy ({data})")
        engine_idle(E)
        tl_data, _ = tl(c)
        dup = next(t for t in tl_data["timelines"] if t["id"] == "tl3")
        check(dup["clipCount"] == 4, f"duplicate has the same clip count ({dup})")
        dup_ids = set(clip_ids(E))
        check(len(dup_ids) == 4 and not (dup_ids & {"v1", "v2", "m1", "s1"}),
              f"duplicate clip ids are fresh ({sorted(dup_ids)})")

        # 4. switch + get_timeline timelineId/name
        data, is_err = call(c, "switch_timeline", {"timelineId": "tl2"})
        check(not is_err and data["ok"] and data["id"] == "tl2",
              f"switch_timeline -> tl2 ({data})")
        gt, is_err = call(c, "get_timeline", {})
        check(not is_err and gt.get("timelineId") == "tl2" and gt.get("timelineName") == "Timeline 2",
              f"get_timeline reports timelineId/Name ({gt.get('timelineId')}, {gt.get('timelineName')})")

        # 5. rename
        data, is_err = call(c, "rename_timeline", {"timelineId": "tl2", "name": "Empty"})
        check(not is_err and data["ok"] and data["name"] == "Empty",
              f"rename_timeline tl2 -> Empty ({data})")
        data, is_err = call(c, "rename_timeline", {"timelineId": "tl2", "name": "   "})
        check(is_err and err_code(data) == "invalid_argument",
              f"rename to whitespace refused ({err_code(data)})")

        # 6. delete (non-last) + last refused
        data, is_err = call(c, "delete_timeline", {"timelineId": "tl3"})
        check(not is_err and data["ok"] and data["id"] == "tl3",
              f"delete_timeline tl3 ({data})")
        data, is_err = call(c, "delete_timeline", {"timelineId": "tl2"})
        check(not is_err and data["ok"], f"delete_timeline tl2 ({data})")
        data, is_err = call(c, "delete_timeline", {"timelineId": "tl1"})
        check(is_err and err_code(data) == "invalid_argument" and "last timeline" in err_msg(data),
              f"cannot delete the last timeline ({err_code(data)}: {err_msg(data)})")

        # 7. unknown id
        data, is_err = call(c, "switch_timeline", {"timelineId": "nope"})
        check(is_err and err_code(data) == "not_found" and "nope" in err_msg(data) and "tl1" in err_msg(data),
              f"unknown timelineId -> not_found naming known ids ({err_msg(data)})")

    finally:
        c.close()
        E.quit()

    log(f"\nPASS {PASSES[0]} FAIL {len(FAILS)}")
    for f in FAILS:
        log("  FAIL " + f)
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
