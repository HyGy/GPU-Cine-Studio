#!/usr/bin/env python3
"""MCP slice 1 add-on: connection approval (AiControl.askBeforeConnect).

Run: tests/mcp/run_mcp_test.sh test_mcp_approval.py

Instances run with GCS_MCP_ASK=1. The prompt is answered through the test
API (AiControl.allowPending() / denyPending()), exactly what the panel's
Allow / Deny buttons call.

  1  pending: initialize OK, tools/list == [get_status, introduce], get_status reveals
     no project, other tools -> approval_pending; the prompt neither
     activates the window nor moves keyboard focus; no "connected" notice
  2  several clients at once -> prompts queued
  3  allow -> list_changed, all tools work, notice shown
  4  same client name reconnects -> not asked again in this app run
  5  deny -> connection_denied; that instance is never asked again while it runs,
     an unpinned relay asks the next running instance instead
     (--pid relay and unpinned relay: no re-pin to another window)
  6  no answer -> auto-deny after askTimeoutMs
  7  askBeforeConnect=false -> no prompt; read-only switch still works
"""
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, RT_DIR, OUT_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402

FAILS = []
PASSES = [0]
LIST_CHANGED = "notifications/tools/list_changed"
ASK = {"GCS_MCP_ASK": "1"}


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


_relays = []


def relay(*extra, name):
    c = McpStdioClient(relay_cmd(*extra), env=relay_env(),
                       stderr_path=os.path.join(OUT_DIR, f"mcp_approval_{name}.stderr.log"))
    _relays.append(c)
    c.initialize(name=name)
    return c


def err_code(data):
    return (data or {}).get("error", {}).get("code")


def active_window():
    return subprocess.run(["xdotool", "getactivewindow"], capture_output=True, text=True,
                          env={**os.environ, "DISPLAY": mcp_env.DISPLAY}).stdout.strip()


def connections_from(inst, pid):
    with open(inst.log_path, errors="replace") as f:
        return f.read().count(f"client connected (pid {pid} ")


def focus_state(inst):
    return inst.eval("String(root.active) + '/' + (root.activeFocusItem ? root.activeFocusItem.toString() : 'none')")


def main():
    instances = []

    def start(name, env=None):
        inst = Instance(name, (), env).start().wait_mcp()
        instances.append(inst)
        return inst

    A = start("A", ASK)
    B = start("B", ASK)
    B.activate()
    b_win = A_win = None
    b_win = B.window_id()
    A_win = A.window_id()
    check(active_window() == b_win, "B is the active window")
    # A processes losing activation asynchronously (its activeFocusItem
    # goes to none a moment after B is active): wait for a stable state.
    wait_until(lambda: A.eval("root.active") is False, 10, "A inactive")
    prev = [None]

    def stable():
        cur = focus_state(A)
        same = cur == prev[0]
        prev[0] = cur
        return same
    wait_until(stable, 10, "A's focus state settled", poll=0.5)
    focus_a = focus_state(A)

    # ---- 1 pending
    log("== 1: pending")
    r1 = relay("--pid", str(A.pid), name="claude-x")
    tools = r1.list_tools()
    check(sorted(t["name"] for t in tools) == ["get_status", "introduce"], "pending: tools/list == [get_status, introduce]")
    data, is_err, _ = r1.call_tool("introduce", {"purpose": "cuts <b>the</b>\n intro"})
    check(not is_err and data.get("approval") == "pending" and A.eval("AiControl.pendingPurpose") == "cuts <b>the</b> intro",
          f"what it is here for stands in the prompt, as plain text ({data})")
    data, is_err, _ = r1.call_tool("get_status")
    check(not is_err and data.get("approval") == "pending" and "project" not in data
          and "otherInstances" not in data and set(data.get("instance", {})) == {"pid"},
          f"pending get_status reveals nothing about the project ({sorted(data)})")
    data, is_err, _ = r1.call_tool("undo")
    check(is_err and err_code(data) == "approval_pending", "pending: undo -> approval_pending")
    check(A.eval("AiControl.pendingClientName") == "claude-x" and A.eval("AiControl.pendingCount") == 1,
          "A shows the prompt for claude-x")
    check(A.eval("aiApprovalPrompt.visible") is True, "prompt panel visible")
    check(A.eval("aiConnectedNotice.opacity") == 0, "no 'connected' notice before approval")
    check(A.eval("AiControl.clients") == [], "pending client not listed in AiControl.clients")
    time.sleep(0.5)
    check(active_window() == b_win, "prompt did not activate A (B still active)")
    check(focus_state(A) == focus_a, f"A's active/focus state unchanged ({focus_state(A)})")

    # ---- 2 queue
    log("== 2: queued prompts")
    r2 = relay("--pid", str(A.pid), name="q-two")
    wait_until(lambda: A.eval("AiControl.pendingCount") == 2, 5, "second prompt queued")
    check(A.eval("AiControl.pendingClientName") == "claude-x", "head of the queue is still the first client")

    # ---- 3 allow
    log("== 3: allow")
    lc = r1.notification_count(LIST_CHANGED)
    A.exec("AiControl.allowPending(); return true;")
    r1.wait_notification(LIST_CHANGED, timeout=5, after_count=lc)
    check(True, "list_changed after Allow")
    check(len(r1.list_tools()) == mcp_env.TOOL_COUNT, "every tool after Allow")
    data, is_err, _ = r1.call_tool("undo")
    check(err_code(data) not in ("approval_pending", "instance_changed") and err_code(data) == "no_project",
          f"tools work after Allow ({err_code(data)})")
    data, is_err, _ = r1.call_tool("get_status")
    check(data.get("approval") == "allowed" and data["project"]["open"] is False, "full get_status after Allow")
    notice = wait_until(lambda: A.eval("aiConnectedNotice.opacity > 0 ? aiConnectedNotice.clientName : ''"), 5,
                        "connected notice")
    check(notice == "claude-x", "'AI client connected: claude-x' notice after Allow")
    check(A.eval("AiControl.pendingClientName") == "q-two", "next prompt: q-two")
    check(active_window() == b_win, "still no window activation")

    # ---- 4 reconnect same name
    log("== 4: same client name again")
    r3 = relay("--pid", str(A.pid), name="claude-x")
    check(len(r3.list_tools()) == mcp_env.TOOL_COUNT, "claude-x reconnect: all tools at once, not asked again")
    check(A.eval("AiControl.pendingCount") == 1, "no new prompt")

    # ---- 5 deny
    log("== 5: deny")
    lc = r2.notification_count(LIST_CHANGED)
    A.exec("AiControl.denyPending(); return true;")
    r2.wait_notification(LIST_CHANGED, timeout=5, after_count=lc)
    data, _, _ = r2.call_tool("get_status")
    check(data.get("appReachable") is False and data.get("reason") == "connection_denied",
          f"denied relay: get_status reason connection_denied ({data.get('reason')})")
    data, is_err, _ = r2.call_tool("undo")
    check(is_err and err_code(data) == "connection_denied", "denied relay: undo -> connection_denied")
    time.sleep(5)
    check(connections_from(A, r2.proc.pid) == 1, "denied --pid relay never reconnects (5 s)")
    check(A.eval("AiControl.pendingCount") == 0, "no prompt again")
    # unpinned relay: a denial holds for that instance only - denied on A, the relay
    # moves on to B, which asks; denied there too, nobody is asked again while both run
    A.activate()
    r4 = relay(name="unpinned")
    wait_until(lambda: A.eval("AiControl.pendingClientName") == "unpinned", 5, "prompt for the unpinned relay on A")
    A.exec("AiControl.denyPending(); return true;")
    wait_until(lambda: B.eval("AiControl.pendingClientName") == "unpinned", 10,
               "denied on A: the unpinned relay asks B")
    check(connections_from(A, r4.proc.pid) == 1, "denied on A: A is not asked again")
    B.exec("AiControl.denyPending(); return true;")
    time.sleep(5)
    data, _, _ = r4.call_tool("get_status")
    check(data.get("reason") == "connection_denied", "unpinned relay denied by both: connection_denied")
    check(connections_from(A, r4.proc.pid) == 1 and connections_from(B, r4.proc.pid) == 1
          and A.eval("AiControl.pendingCount") == 0 and B.eval("AiControl.pendingCount") == 0,
          "denied by A and B: neither is asked again (no ping-pong)")
    # the user's case: the denying app quits and is started again -> the new one asks
    B.quit()
    C = start("C", ASK)
    wait_until(lambda: C.eval("AiControl.pendingClientName") == "unpinned", 15,
               "B quit, C started: the unpinned relay asks C")
    C.exec("AiControl.denyPending(); return true;")

    # ---- 6 timeout
    log("== 6: auto-deny")
    A.exec("AiControl.askTimeoutMs = 2000; return true;")
    r5 = relay("--pid", str(A.pid), name="slow")
    wait_until(lambda: A.eval("AiControl.pendingClientName") == "slow", 5, "prompt for slow")
    t0 = time.monotonic()
    wait_until(lambda: A.eval("AiControl.pendingCount") == 0, 8, "auto-deny")
    check(1.5 < time.monotonic() - t0 < 4.0, f"auto-denied after ~2 s ({time.monotonic() - t0:.1f}s)")
    wait_until(lambda: r5.call_tool("get_status")[0].get("reason") == "connection_denied", 5, "slow relay denied")
    data, _, _ = r5.call_tool("get_status")
    check("did not allow" in data.get("message", ""), "timeout message")
    A.exec("AiControl.askTimeoutMs = 120000; return true;")

    # ---- 7 ask off, read-only
    log("== 7: askBeforeConnect off, read-only")
    A.exec("AiControl.askBeforeConnect = false; return true;")
    r6 = relay("--pid", str(A.pid), name="new-name")
    check(len(r6.list_tools()) == mcp_env.TOOL_COUNT and A.eval("AiControl.pendingCount") == 0, "ask off: no prompt")
    lc = r6.notification_count(LIST_CHANGED)
    A.exec("AiControl.readOnly = true; return true;")
    r6.wait_notification(LIST_CHANGED, timeout=5, after_count=lc)
    ro_tools = r6.list_tools()
    check(len(ro_tools) == mcp_env.READ_ONLY_COUNT and all(t["annotations"]["readOnlyHint"] for t in ro_tools)
          and "get_status" in [t["name"] for t in ro_tools], f"read-only: edit tools hidden, the read-only tools stay ({len(ro_tools)}, {[t['name'] for t in ro_tools if not t['annotations']['readOnlyHint']]})")
    data, is_err, _ = r6.call_tool("undo")
    check(is_err and err_code(data) == "denied", "read-only: edit -> denied")
    A.exec("AiControl.readOnly = false; return true;")

    # ---- teardown
    log("== teardown")
    for inst in (A, C):
        inst.quit()
    for c in _relays:
        rc = c.close()
        check(rc == 0, f"relay {' '.join(c.cmd[1:])} exits 0 on stdin EOF")
        check(not c.bad_lines, "relay stdout only JSON")
    left = os.listdir(RT_DIR) if os.path.isdir(RT_DIR) else []
    check(left == [], f"no leftover files ({left})")
    for inst in instances:
        check(inst.proc.returncode == 0, f"{inst.name} exit code 0")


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
