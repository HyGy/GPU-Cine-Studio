#!/usr/bin/env python3
"""MCP phase 2 slice 1: per-instance MCP server + `gpu-cine-studio --mcp` relay.

Run: tests/mcp/run_mcp_test.sh test_mcp_transport.py
(isolated XDG_RUNTIME_DIR / XDG_CONFIG_HOME, own display, no app started by
the runner - this test starts and quits its own instances.)

Sections (plan slice 1, item 6):
  j  relay purity (strace) + time to the first initialize reply, app down
  a  relay with no instance: local initialize, tools/list == [get_status],
     get_status appReachable:false, other tools -> app_not_running
  h  stale cleanup at instance start (dead pid, reused pid, foreign exe);
     the relay never deletes files
  b  instance A starts -> list_changed within 4 s; tools from the app;
     get_status instance.pid == A; "AI client connected" notice
  i  permissions: dir 0700, sock 0600, json 0600
  E  edit + undo through the relay (set_track on the golden fixture)
  c  two instances: pin to the most recently active; stays pinned; --pid A;
     otherInstances
  i  5th connection refused with -32000
  d  pinned instance quits: list_changed, app_not_running, re-pin to A,
     instance_changed until one read succeeded, then edits work
  e  --pid B relay: app_not_running for good, no switch to a new B
  f  app restart: unpinned relay reconnects to the new instance (no relay
     restart), list_changed, instance_changed until a read
  g  AiControl.serverEnabled off/on via the test API; --mcp-server=off and
     ai/enableForNewWindows=false start without a socket
  z  relays exit 0 on stdin EOF; no leftover files after every instance quit
"""
import json
import os
import re
import shutil
import stat
import statistics
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, RT_DIR, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient, RawSocketClient  # noqa: E402

sys.path.append(mcp_env.UI_DIR)
import golden_fixture  # noqa: E402

FAILS = []
PASSES = [0]
LIST_CHANGED = "notifications/tools/list_changed"


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


_relays = []


def relay(*extra, name="relay"):
    c = McpStdioClient(relay_cmd(*extra), env=relay_env(),
                       stderr_path=os.path.join(OUT_DIR, f"mcp_{name}.stderr.log"))
    _relays.append(c)
    return c


def status(c):
    data, is_err, raw = c.call_tool("get_status")
    return data, is_err


def err_code(data):
    return (data or {}).get("error", {}).get("code")


# ---------------------------------------------------------------- j: purity

FORBIDDEN = [
    (re.compile(r"/dev/dri|/dev/nvidia|/dev/kfd|/dev/accel"), "GPU device"),
    (re.compile(r"\.X11-unix|/tmp/\.X\d"), "X11 socket"),
    (re.compile(r"pulse", re.I), "PulseAudio"),
    (re.compile(r"registry\.[^\"]*\.bin|gstreamer-1\.0/(?!.*\.so\.)"), "GStreamer registry/plugins"),
    (re.compile(r"libGLX_|libEGL_|libnvidia|_dri\.so|libvulkan_|mesa", re.I), "vendor GL/Vulkan driver"),
    (re.compile(r"wayland-\d"), "Wayland socket"),
]


def section_purity():
    log("== j: relay purity + startup time (app down)")
    if not shutil.which("strace"):
        check(False, "strace available")
        return
    init = os.path.join(RUN_DIR, "init.jsonl")
    with open(init, "w") as f:
        f.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize",
                            "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                       "clientInfo": {"name": "strace"}}}) + "\n")
    trace = os.path.join(OUT_DIR, "mcp_relay_strace.txt")
    with open(init) as fin:
        r = subprocess.run(["strace", "-f", "-o", trace, "-e", "trace=openat,open,connect,ioctl,socket",
                            *relay_cmd()], stdin=fin, capture_output=True, env=relay_env(), timeout=30)
    out = r.stdout.decode()
    check(r.returncode == 0, f"strace'd relay exit 0 (rc {r.returncode})")
    lines = [l for l in out.splitlines() if l.strip()]
    check(len(lines) == 1 and json.loads(lines[0]).get("id") == 1, "stdout = exactly one JSON-RPC reply")
    with open(trace) as f:
        tr = f.read().splitlines()
    opened = [l for l in tr if "ENOENT" not in l]
    for rx, what in FORBIDDEN:
        hits = [l for l in opened if rx.search(l)]
        check(not hits, f"no {what} access" + (f": {hits[:2]}" if hits else ""))
    calls = [l for l in tr if re.search(r"\b(connect|ioctl|socket)\(", l)]
    check(not calls, f"no connect/ioctl/socket calls ({len(calls)})" + (f": {calls[:3]}" if calls else ""))
    glvnd = sorted({m.group(0) for l in opened for m in [re.search(r"lib(GL|EGL|OpenGL|GLX|GLdispatch)\.so[.\d]*", l)] if m})
    log(f"       (link-time GLVND dispatch libraries mapped by ld.so, no driver loaded: {glvnd})")

    times = []
    for _ in range(5):
        t0 = time.monotonic()
        c = McpStdioClient(relay_cmd(), env=relay_env())
        c.initialize(name="timing")
        times.append((time.monotonic() - t0) * 1000)
        c.close()
    med = statistics.median(times)
    log(f"       startup to first initialize reply: median {med:.1f} ms (runs {[round(t, 1) for t in times]})")
    check(med < 150, f"relay startup median {med:.1f} ms < 150 ms")

    r = subprocess.run(relay_cmd("--version"), capture_output=True, env=relay_env(), timeout=10)
    check(r.returncode == 0 and b"MCP relay" in r.stdout, "--mcp --version")
    r = subprocess.run(relay_cmd("--help"), capture_output=True, env=relay_env(), timeout=10)
    check(r.returncode == 0 and b"--pid" in r.stdout, "--mcp --help")
    r = subprocess.run(relay_cmd("--bogus"), capture_output=True, env=relay_env(), timeout=10)
    check(r.returncode == 2 and not r.stdout, "unknown relay argument -> exit 2, nothing on stdout")


# ---------------------------------------------------------------- a: detached

def section_detached(c):
    log("== a: relay with no instance")
    init = c.initialize()
    check(init["protocolVersion"] == "2025-06-18", "initialize answered by the relay (2025-06-18)")
    check(init["capabilities"]["tools"]["listChanged"] is True, "listChanged capability")
    check("not" in init.get("instructions", "") and "running" in init.get("instructions", ""),
          "instructions say no window is running")
    check("result" in c.request("ping"), "ping")
    tools = c.list_tools()
    check([t["name"] for t in tools] == ["get_status"], "tools/list == [get_status]")
    data, is_err = status(c)
    check(not is_err and data["appReachable"] is False and data["reason"] == "not_running"
          and data["runningInstances"] == [], f"get_status appReachable:false, no instances ({data})")
    data, is_err, _ = c.call_tool("set_track", {"trackId": "A1", "volume": 0.5})
    check(is_err and err_code(data) == "app_not_running", "edit tool -> isError app_not_running")
    r = c.request("resources/list", {})
    check(r.get("error", {}).get("code") == -32601, "unknown method -> -32601")
    r = c.request("ping", req_id="__relay_tools__")
    check(r.get("error", {}).get("code") == -32600, "reserved id -> -32600")
    c.send_raw("{broken\n")
    r = c.wait_response(None)
    check(r.get("error", {}).get("code") == -32700, "parse error -> -32700")
    c.send_raw('[{"jsonrpc":"2.0","id":99,"method":"ping"}]\n')
    r = c.wait_response(None)
    check(r.get("error", {}).get("code") == -32600, "batch -> -32600")


# ---------------------------------------------------------------- h: stale files

def proc_start_time(pid):
    with open(f"/proc/{pid}/stat") as f:
        s = f.read()
    return int(s[s.rindex(")") + 2:].split()[19])


def dead_pid():
    p = subprocess.Popen(["/bin/true"])
    p.wait()
    return p.pid


def make_stale_files():
    os.makedirs(RT_DIR, mode=0o700, exist_ok=True)
    os.chmod(RT_DIR, 0o700)
    d = dead_pid()
    # A live process that is not gpu-cine-studio: one with the right
    # startTime (foreign exe) and our own pid with a wrong one (pid reuse).
    sleeper = subprocess.Popen(["sleep", "600"])
    with open(mcp_env.PID_FILE, "a") as f:
        f.write(f"{sleeper.pid}\n")
    me = os.getpid()
    fakes = {
        f"{d}.json": {"pid": d, "startTime": 1, "lastActiveMs": 9e12, "socket": os.path.join(RT_DIR, f"{d}.sock")},
        f"{d}.sock": None,
        f"{me}.json": {"pid": me, "startTime": proc_start_time(me) + 5, "lastActiveMs": 9e12},
        f"{sleeper.pid}.json": {"pid": sleeper.pid, "startTime": proc_start_time(sleeper.pid), "lastActiveMs": 9e12},
        f"{sleeper.pid}.sock": None,
    }
    for name, content in fakes.items():
        with open(os.path.join(RT_DIR, name), "w") as f:
            if content is not None:
                json.dump(content, f)
    return sleeper, sorted(fakes)


# ---------------------------------------------------------------- main

def main():
    fx_dir = tempfile.mkdtemp(prefix="fx.", dir=RUN_DIR)
    fixture = golden_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    instances = []

    def start(name, *args, env=None, mcp=True):
        inst = Instance(name, args, env).start()
        instances.append(inst)
        if mcp:
            inst.wait_mcp()
        return inst

    section_purity()

    sleeper, fakes = make_stale_files()
    r1 = relay(name="r1")
    section_detached(r1)
    check(all(os.path.exists(os.path.join(RT_DIR, n)) for n in fakes), "relay never deletes (stale) files")

    # ---- h + b
    log("== h/b: instance A start, stale cleanup, relay attaches")
    lc_before = r1.notification_count(LIST_CHANGED)
    A = start("A")
    t_sock = time.monotonic()
    left = sorted(n for n in os.listdir(RT_DIR))
    check(left == sorted([f"{A.pid}.json", f"{A.pid}.sock"]),
          f"stale files removed at start, only A's remain ({left})")
    sleeper.kill()
    sleeper.wait()
    t_lc = r1.wait_notification(LIST_CHANGED, timeout=8, after_count=lc_before)
    check(t_lc - t_sock < 4.0, f"list_changed {t_lc - t_sock:.2f}s after A's socket appeared (< 4 s)")
    tools = r1.list_tools()
    names = [t["name"] for t in tools]
    check("get_status" in names and "set_track" in names and "undo" in names and len(names) == mcp_env.TOOL_COUNT,
          f"tools/list from the app: {len(names)} tools")
    check(not {"exec", "eval", "save_project", "render"} & set(names), "no exec/eval/save/render tool")
    ro = {t["name"]: t.get("annotations", {}).get("readOnlyHint") for t in tools}
    check(ro.get("get_status") is True and ro.get("set_track") is False, "readOnlyHint annotations")
    data, is_err = status(r1)
    check(not is_err and data["instance"]["pid"] == A.pid and data["appReachable"] is True,
          f"get_status via relay -> pid A ({A.pid})")
    check(data["app"]["gstreamer"].startswith("GStreamer 1.28"), f"app runs on {data['app']['gstreamer']}")
    check(data["aiControl"]["clients"] == ["gcs-test"], f"aiControl.clients ({data['aiControl']['clients']})")
    notice = wait_until(lambda: A.eval("aiConnectedNotice.opacity > 0 ? aiConnectedNotice.clientName : ''"), 5,
                        "AI client connected notice")
    check(notice == "gcs-test", "non-modal 'AI client connected: gcs-test' notice shown")
    check(A.eval("AiControl.state") == "connected", "AiControl.state == connected")

    # ---- i: permissions
    log("== i: permissions")
    mode = lambda p: stat.S_IMODE(os.lstat(p).st_mode)
    check(mode(RT_DIR) == 0o700, f"runtime dir 0700 ({oct(mode(RT_DIR))})")
    check(mode(mcp_env.sock_path(A.pid)) == 0o600, f"socket 0600 ({oct(mode(mcp_env.sock_path(A.pid)))})")
    check(mode(mcp_env.json_path(A.pid)) == 0o600, f"discovery json 0600 ({oct(mode(mcp_env.json_path(A.pid)))})")
    disc = mcp_env.read_json(A.pid)
    check(disc["pid"] == A.pid and disc["socket"] == mcp_env.sock_path(A.pid) and disc["startTime"] > 0
          and disc["instanceId"], "discovery json fields")

    # ---- E: edit + undo through the relay
    log("== E: edit + undo through the relay")
    A.load_project(fixture, 9)
    wait_until(lambda: (mcp_env.read_json(A.pid) or {}).get("projectName") == "golden", 5,
               "projectName in A's discovery file")
    data, _ = status(r1)
    check(data["project"]["open"] is True and data["project"]["name"] == "golden", "get_status sees the project")
    rev = data["revision"]
    data, is_err, _ = r1.call_tool("set_track", {"trackId": "A1", "volume": 0.5, "expectedRevision": rev})
    check(not is_err and data.get("applied") is True and data.get("undoLabel", "").startswith("AI: "),
          f"set_track via MCP applied, label {data.get('undoLabel')!r}")
    vol = A.eval("(function(){var m=root.timelinePanelRef.tracksModel;for(var i=0;i<m.count;i++)"
                 "if(m.get(i).trackId==='A1')return m.get(i).volume;return -1;})()")
    check(abs(vol - 0.5) < 1e-9, f"A1 volume is 0.5 in the model ({vol})")
    label = A.eval("root.timelinePanelRef.undoStackLabels ? root.timelinePanelRef.undoStackLabels() : ''")
    data, is_err, _ = r1.call_tool("set_track", {"trackId": "A1", "volume": 0.7, "expectedRevision": rev})
    check(is_err and err_code(data) == "conflict", "stale expectedRevision -> conflict")
    data, is_err, _ = r1.call_tool("undo", {})
    check(not is_err and data.get("applied") is True, "undo via MCP")
    vol = A.eval("(function(){var m=root.timelinePanelRef.tracksModel;for(var i=0;i<m.count;i++)"
                 "if(m.get(i).trackId==='A1')return m.get(i).volume;return -1;})()")
    check(abs(vol - 1.0) < 1e-9, f"A1 volume back to 1 ({vol})")
    _ = label

    # ---- c: two instances
    log("== c: two instances, pinning, --pid")
    B = start("B")
    B.activate()
    ja, jb = mcp_env.read_json(A.pid), mcp_env.read_json(B.pid)
    check(jb["lastActiveMs"] > ja["lastActiveMs"], "B is the most recently active")
    r2 = relay(name="r2")
    r2.initialize()
    data, _ = status(r2)
    check(data.get("instance", {}).get("pid") == B.pid, f"new relay pins B ({data.get('instance')})")
    check([o["pid"] for o in data["otherInstances"]] == [A.pid], "r2 get_status: otherInstances == [A]")
    check("--pid" in data.get("hint", ""), "hint mentions --pid")
    A.activate()
    time.sleep(0.6)
    data, _ = status(r2)
    check(data["instance"]["pid"] == B.pid, "r2 stays on B after A was activated")
    r3 = relay("--pid", str(A.pid), name="r3")
    r3.initialize()
    data, _ = status(r3)
    check(data["instance"]["pid"] == A.pid, "--pid A relay -> A")
    check([o["pid"] for o in data["otherInstances"]] == [B.pid], "r3 get_status: otherInstances == [B]")
    data, _ = status(r1)
    check(data["instance"]["pid"] == A.pid, "r1 still on A")

    # ---- i: session limit (A has r1 + r3)
    log("== i: session limit")
    raws = []
    for _ in range(2):
        rc = RawSocketClient(mcp_env.sock_path(A.pid))
        rc.initialize(name="raw")
        raws.append(rc)
    fifth = RawSocketClient(mcp_env.sock_path(A.pid))
    r = fifth.wait_response(None, timeout=5)
    check(r.get("error", {}).get("code") == -32000 and "4" in r["error"]["message"],
          f"5th connection refused with -32000 ({r.get('error')})")
    check(fifth.wait_closed(5), "5th connection closed by the app")
    fifth.close()
    for rc in raws:
        rc.close()
    wait_until(lambda: len(A.eval("AiControl.clients")) == 2, 5, "A back to 2 clients")

    # ---- d + e: B quits
    log("== d/e: pinned instance B quits")
    r4 = relay("--pid", str(B.pid), name="r4")
    r4.initialize()
    data, _ = status(r4)
    check(data["instance"]["pid"] == B.pid, "--pid B relay -> B")
    lc2, lc4 = r2.notification_count(LIST_CHANGED), r4.notification_count(LIST_CHANGED)
    old_b = B.pid
    B.quit()
    r2.wait_notification(LIST_CHANGED, timeout=5, after_count=lc2)
    r4.wait_notification(LIST_CHANGED, timeout=5, after_count=lc4)
    check(True, "list_changed on both relays after B quit")
    check(not os.path.exists(mcp_env.sock_path(old_b)) and not os.path.exists(mcp_env.json_path(old_b)),
          "B removed its socket + json on quit")
    data, is_err, _ = r2.call_tool("delete_clips", {"clipIds": ["v2b"]})
    check(is_err and err_code(data) in ("app_not_running", "instance_changed"),
          f"edit right after B quit -> {err_code(data)}")
    # Re-pin to A (rescan every 2 s) -> list_changed again.
    wait_until(lambda: r2.notification_count(LIST_CHANGED) >= lc2 + 2, 8, "r2 re-pin list_changed")
    data, is_err, _ = r2.call_tool("set_track", {"trackId": "A1", "volume": 0.5})
    check(is_err and err_code(data) == "instance_changed" and data["error"]["details"]["pid"] == A.pid,
          f"edit after re-pin -> instance_changed (pid {data.get('error', {}).get('details', {}).get('pid')})")
    check(A.eval("root.timelinePanelRef.undoCount") == 0 and A.eval("root.timelinePanelRef.redoCount") == 1,
          "refused edit did not reach A")
    data, is_err = status(r2)
    check(not is_err and data["instance"]["pid"] == A.pid, "read after re-pin -> A")
    data, is_err, _ = r2.call_tool("set_track", {"trackId": "A1", "volume": 0.5})
    check(not is_err and data.get("applied") is True, "edit allowed after one successful read")
    data, is_err, _ = r2.call_tool("undo", {})
    check(not is_err and data.get("applied") is True, "undo it")
    # e: --pid B stays detached
    data, is_err = status(r4)
    check(not is_err and data["appReachable"] is False and data["pinnedPid"] == old_b
          and data["reason"] == "not_running", "--pid B relay: get_status appReachable:false, pinnedPid B")
    data, is_err, _ = r4.call_tool("undo", {})
    check(is_err and err_code(data) == "app_not_running" and str(old_b) in data["error"]["message"],
          "--pid B relay: edit -> app_not_running (pid B)")
    B2 = start("B2")
    time.sleep(4.5)
    data, is_err = status(r4)
    check(data.get("appReachable") is False and B2.pid in [i["pid"] for i in data["runningInstances"]],
          "--pid B relay does not switch to the new B (lists it in runningInstances)")
    check(r4.list_tools() and [t["name"] for t in r4.list_tools()] == ["get_status"], "--pid B relay: only get_status")

    # ---- f: app restart
    log("== f: app restart (quit B2 and A, start A')")
    B2.quit()
    lc1, lc2 = r1.notification_count(LIST_CHANGED), r2.notification_count(LIST_CHANGED)
    A.quit()
    r1.wait_notification(LIST_CHANGED, timeout=5, after_count=lc1)
    data, is_err = status(r1)
    check(data.get("appReachable") is False and data.get("runningInstances") == [], "all down: r1 detached")
    data, is_err = status(r3)
    check(data.get("appReachable") is False and data.get("pinnedPid") == A.pid, "r3 (--pid A) detached")
    A2 = start("A2")
    t_sock = time.monotonic()
    t1 = r1.wait_notification(LIST_CHANGED, timeout=8, after_count=lc1 + 1)
    check(t1 - t_sock < 4.0, f"r1 reconnected to the restarted app ({t1 - t_sock:.2f}s, no relay restart)")
    data, is_err, _ = r1.call_tool("undo", {})
    check(is_err and err_code(data) == "instance_changed", "r1 edit after restart -> instance_changed")
    data, is_err = status(r1)
    check(not is_err and data["instance"]["pid"] == A2.pid, "r1 get_status -> A'")
    data, is_err, _ = r1.call_tool("undo", {})
    check(err_code(data) != "instance_changed", f"r1 edits allowed again ({err_code(data)})")
    wait_until(lambda: r2.notification_count(LIST_CHANGED) >= lc2 + 2, 8, "r2 reconnect")
    data, _ = status(r2)
    check(data["instance"]["pid"] == A2.pid, "r2 also reconnected to A'")
    data, _ = status(r3)
    check(data.get("appReachable") is False, "--pid A relay does not switch to A'")

    # ---- g: switch
    log("== g: AI control switch")
    lc1 = r1.notification_count(LIST_CHANGED)
    A2.exec("AiControl.serverEnabled = false; return true;")
    wait_until(lambda: not os.path.exists(mcp_env.sock_path(A2.pid)) and not os.path.exists(mcp_env.json_path(A2.pid)),
               5, "socket + json removed when switched off")
    check(True, "switch off: <pid>.sock and <pid>.json gone")
    check(A2.eval("AiControl.state") == "off", "AiControl.state == off")
    r1.wait_notification(LIST_CHANGED, timeout=5, after_count=lc1)
    data, _ = status(r1)
    check(data.get("appReachable") is False and data.get("reason") == "ai_control_off"
          and data.get("pinnedPid") == A2.pid, f"relay detached, reason ai_control_off ({data.get('reason')})")
    A2.exec("AiControl.serverEnabled = true; return true;")
    A2.wait_mcp()
    r1.wait_notification(LIST_CHANGED, timeout=8, after_count=lc1 + 1)
    data, _ = status(r1)
    check(data.get("instance", {}).get("pid") == A2.pid, "switch on: relay back on the same instance")
    data, is_err, _ = r1.call_tool("undo", {})
    check(err_code(data) != "instance_changed", "same instance again: no instance_changed")

    C = start("C", "--mcp-server=off", mcp=False)
    time.sleep(2)
    check(not os.path.exists(mcp_env.sock_path(C.pid)) and C.eval("AiControl.state") == "off"
          and C.eval("AiControl.serverEnabled") is False, "--mcp-server=off: no socket")
    cfg = tempfile.mkdtemp(prefix="cfg.", dir=RUN_DIR)
    os.makedirs(os.path.join(cfg, "gpu-cine-studio"))
    with open(os.path.join(cfg, "gpu-cine-studio", "gpu-cine-studio.conf"), "w") as f:
        f.write("[autosave]\nenabled=false\n\n[ai]\nenableForNewWindows=false\n")
    D = start("D", env={"XDG_CONFIG_HOME": cfg}, mcp=False)
    time.sleep(2)
    check(not os.path.exists(mcp_env.sock_path(D.pid)) and D.eval("AiControl.serverEnabled") is False
          and D.eval("AiControl.enableForNewWindows") is False, "ai/enableForNewWindows=false: no socket")
    data, _ = status(r1)
    check([o["pid"] for o in data["otherInstances"]] == [], "instances with AI off are not listed")

    # ---- z: teardown
    log("== z: teardown")
    for c in (C, D, A2):
        c.quit()
    for c in _relays:
        if not c.closed:
            rc = c.close()
            check(rc == 0, f"relay {' '.join(c.cmd[1:])} exits 0 on stdin EOF")
    for c in _relays:
        check(not c.bad_lines, f"relay stdout only JSON ({c.bad_lines[:2]})")
    left = [n for n in os.listdir(RT_DIR)] if os.path.isdir(RT_DIR) else []
    check(left == [], f"no leftover files in the runtime dir ({left})")
    for inst in instances:
        check(inst.proc.returncode == 0, f"{inst.name} exit code 0 ({inst.proc.returncode})")
        with open(inst.log_path, errors="replace") as f:
            txt = f.read()
        check("crashed" not in txt, f"{inst.name}: no crash in the log")


if __name__ == "__main__":
    t0 = time.monotonic()
    try:
        main()
    except Exception as e:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        FAILS.append(f"exception: {e!r}")
    finally:
        for c in _relays:
            if c.proc.poll() is None:
                c.proc.kill()
    log(f"\n{PASSES[0]} checks passed, {len(FAILS)} failed ({time.monotonic() - t0:.0f} s)")
    for f in FAILS:
        log(f"  FAILED: {f}")
    sys.exit(1 if FAILS else 0)
