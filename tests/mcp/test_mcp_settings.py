#!/usr/bin/env python3
"""MCP: Settings > AI page.

Run: tests/mcp/run_mcp_test.sh test_mcp_settings.py

Real mouse clicks (xdotool on the test display) on the page's controls:

  a  page content: PID, socket path, "0 of 4 connected", copy boxes
  b  "MCP server for this window": socket + discovery file disappear /
     reappear live, indicator rule (dim "AI off" while the master switch is on)
  c  clients text lists a connected client; "Disconnect all" drops it
  d  "Read-only mode": tools/list shrinks to the readOnlyHint tools, back again
  e  master switch: server off + indicator hidden + per-window switch disabled,
     and back on; persisted (ai/enableForNewWindows) across a restart
  f  "Ask before an AI client connects" persisted across a restart (ai/askBeforeConnect)
     and honoured: an approval prompt appears; "Forget approvals"
  g  Copy buttons: clipboard (xsel on the test display) holds the exact
     `claude mcp add ...` command / JSON snippet, "Copied" feedback fades
  h  APPIMAGE env path is used in the command
  i  screenshots of the page (ai_settings_*.png in the output dir)
"""
import json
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
XENV = {**os.environ, "DISPLAY": mcp_env.DISPLAY}


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def xdo(*a):
    return subprocess.run(["xdotool", *a], env=XENV, capture_output=True, text=True, timeout=10).stdout


def item(inst, name, expr):
    """Evaluate expr with `it` = the AI page item named `name`."""
    return inst.eval(f"(function(){{var it=settingsWindow.findAiItem({json.dumps(name)}); "
                     f"if(!it) return null; return {expr};}})()")


def click(inst, name, until=None):
    """Real click on the centre of the named page item. For a checkbox the
    click is retried (up to 5 times) when its checked state did not flip;
    `until` is accepted for readability only."""
    for attempt in range(5):
        before = item(inst, name, "it.checkable ? it.checked : null")
        _click(inst, name)
        if before is None:
            return
        end = time.monotonic() + 1.5
        while time.monotonic() < end:
            if item(inst, name, "it.checked") != before:
                return
            time.sleep(0.1)
        log(f"  (click on {name} had no effect, retry {attempt + 1})")


def _click(inst, name):
    inst.exec(f"settingsWindow.revealAiItem({json.dumps(name)}); return true;")
    inst.settle()
    pos = item(inst, name, "(function(){var p=it.mapToGlobal(it.width/2, it.height/2); "
                           "return {x:Math.round(p.x), y:Math.round(p.y)};})()")
    xdo("mousemove", str(pos["x"] + 1), str(pos["y"]))
    xdo("mousemove", str(pos["x"]), str(pos["y"]))
    wait_until(lambda: item(inst, name, "it.hovered") is True, 5, f"pointer over {name}")
    inst.settle()
    xdo("mousedown", "1")
    time.sleep(0.25)
    xdo("mouseup", "1")
    inst.settle()


def checked(inst, name):
    return item(inst, name, "it.checked")


def open_page(inst):
    inst.exec("settingsWindow.showAiPage(); return true;")
    wait_until(lambda: inst.eval("settingsWindow.visible") is True and
               item(inst, "aiPidText", "it.visible && it.width > 0") is True, 10, "AI page visible")
    inst.settle()


def shot(name):
    path = os.path.join(OUT_DIR, f"ai_settings_{name}.png")
    subprocess.run(["import", "-window", "root", path], env=XENV, capture_output=True, timeout=20)
    log(f"  screenshot {path}")


def indicator(inst):
    return inst.eval("(function(){return {v: aiStatusIndicator.visible, l: aiStatusIndicator.label, "
                     "o: aiStatusIndicator.children[0].opacity};})()")


def clipboard():
    return subprocess.run(["xsel", "-b", "-o"], env=XENV, capture_output=True, text=True, timeout=5).stdout


def sock_exists(inst):
    return os.path.exists(mcp_env.sock_path(inst.pid))


def start(name, env=None, mcp=True):
    inst = Instance(name, (), env).start()
    return inst.wait_mcp() if mcp else inst


def main():
    insts = []
    relays = []

    def relay(inst, name):
        c = McpStdioClient(relay_cmd("--pid", str(inst.pid)), env=relay_env(),
                           stderr_path=os.path.join(OUT_DIR, f"mcp_settings_{name}.stderr.log"))
        relays.append(c)
        c.initialize(name=name)
        return c

    # GCS_MCP_ASK="" lets the persisted ai/askBeforeConnect decide (the
    # harness default is "0", which overrides the setting).
    SETTING_ASK = {"GCS_MCP_ASK": "", "GCS_MCP_INTRODUCE": "1"}
    try:
        A = start("A", SETTING_ASK)
        insts.append(A)
        A.activate()

        # ---- a
        log("== a: page content")
        open_page(A)
        check(A.eval("AiControl.askBeforeConnect") is True, "ask-before-connect defaults to true")
        check(checked(A, "aiMasterSwitch") is True and checked(A, "aiWindowSwitch") is True
              and checked(A, "aiAskSwitch") is True and checked(A, "aiReadOnlySwitch") is False,
              "defaults: master on, window on, ask on, read-only off")
        check(item(A, "aiPidText", "it.text") == str(A.pid), f"PID text == {A.pid}")
        check(item(A, "aiSocketText", "it.text") == mcp_env.sock_path(A.pid), "socket text == runtime-dir socket path")
        check(item(A, "aiClientsText", "it.text") == "0 of 4 connected", "clients text: 0 of 4 connected")
        check(item(A, "aiDisconnectAll", "it.enabled") is False and item(A, "aiForgetApprovals", "it.enabled") is False,
              "Disconnect all / Forget approvals disabled when nothing to do")
        shot("default")

        # ---- b
        log("== b: per-window switch")
        check(sock_exists(A), "socket exists")
        click(A, "aiWindowSwitch", lambda: not sock_exists(A))
        wait_until(lambda: not sock_exists(A) and mcp_env.read_json(A.pid) is None, 10, "socket + json removed")
        check(checked(A, "aiWindowSwitch") is False and A.eval("AiControl.serverEnabled") is False,
              "window switch off -> server off")
        ind = indicator(A)
        check(ind["v"] and ind["l"] == "AI off" and ind["o"] < 1, f"indicator dim 'AI off' ({ind})")
        check(item(A, "aiSocketText", "it.text") == "(server off)", "socket text '(server off)'")
        shot("window_off")
        click(A, "aiWindowSwitch", lambda: sock_exists(A))
        wait_until(lambda: sock_exists(A) and mcp_env.read_json(A.pid), 10, "socket + json back")
        check(indicator(A)["l"] == "AI", f"indicator back to 'AI' ({indicator(A)})")
        check(item(A, "aiSocketText", "it.text") == mcp_env.sock_path(A.pid), "socket text back")

        # ---- g (copy) while the page is fresh
        log("== g: copy buttons")
        binary = os.path.realpath(mcp_env.APP_BIN)
        exp_cmd = f"claude mcp add --scope local gpu-cine-studio -- {binary} --mcp"
        check(item(A, "aiCommandBox", "it.text") == exp_cmd, f"command box text ({item(A, 'aiCommandBox', 'it.text')!r})")
        click(A, "aiCommandBoxCopy")
        check(clipboard() == exp_cmd, f"clipboard == command ({clipboard()!r})")
        check(item(A, "aiCommandBoxCopied", "it.text") == "Copied to clipboard", "'Copied' feedback shown")
        shot("copied")
        wait_until(lambda: item(A, "aiCommandBoxCopied", "it.text") == "", 6, "'Copied' feedback fades")
        click(A, "aiJsonBoxCopy")
        j = json.loads(clipboard())
        check(j == {"command": binary, "args": ["--mcp"]}, f"clipboard JSON snippet ({j})")
        xdo("mousemove", "5", "5")

        # ---- c
        log("== c: clients")
        c1 = relay(A, "settings-client")
        wait_until(lambda: A.eval("AiControl.approvalPending") is True, 10, "approval prompt (ask is on)")
        A.exec("AiControl.allowPending(); return true;")
        n_all = len(c1.list_tools())
        wait_until(lambda: A.eval("AiControl.clientCount") == 1, 10, "client connected")
        txt = item(A, "aiClientsText", "it.text")
        check(txt == "1 of 4 connected", f"clients text ({txt!r})")
        A.eval("aiStatusIndicator.clicked()")
        check(A.eval("settingsWindow.visible") is True, "the AI pill opens the page")
        c2 = relay(A, "second-client")
        wait_until(lambda: A.eval("AiControl.approvalPending") is True, 10, "approval prompt of the second")
        A.exec("AiControl.allowPending(); return true;")
        wait_until(lambda: A.eval("AiControl.clientCount") == 2, 10, "two clients")
        d, err, _ = c2.call_tool("get_timeline")
        check(err and d["error"]["code"] == "introduce_first", f"no other tool before it said what it is here for ({d})")
        check(c2.call_tool("introduce", {"purpose": " \n "})[1], "an empty purpose is refused")
        d, err, _ = c2.call_tool("introduce", {"purpose": "Subagent: checks the subtitles " + "x" * 200})
        check(not err and len(d["purpose"]) == 120, "introduce, cut to 120 characters")
        c2.call_tool("introduce", {"purpose": "Subagent: checks the subtitles"})
        check(A.eval("aiConnectedNotice.purpose") == "Subagent: checks the subtitles", "the notice shows it")
        d, err, _ = c2.call_tool("get_timeline")
        check("introduce_first" not in json.dumps(d), f"then the tools answer ({str(d)[:120]})")
        c2.call_tool("get_status")
        con = A.eval("AiControl.connections()")
        now = time.time() * 1000
        check([c["name"] for c in con] == ["settings-client", "second-client"] and all(0 <= now - c["since"] < 60000 for c in con)
              and all(c["pid"] == os.getpid() and c["folder"] == os.getcwd() for c in con)
              and con[1]["lastTool"] == "get_status" and con[1]["lastAt"] >= con[1]["since"], f"each connection: who, since when, last request ({con})")
        A.settle()
        check("Connected since" in item(A, "aiConnectionText1", "it.text"), "... listed on the page")
        check(item(A, "aiConnectionPurpose1", "it.text") == "Subagent: checks the subtitles"
              and "Has not said" in item(A, "aiConnectionPurpose0", "it.text"), "... each with what it is here for")
        shot("connections")
        click(A, "aiDisconnect1")
        wait_until(lambda: A.eval("AiControl.clients.join()") == "settings-client", 5, "only the second is gone")
        time.sleep(3)   # the relay looks for a window every 2 s
        d, err, _ = c2.call_tool("get_timeline")
        check(A.eval("AiControl.clients.join()") == "settings-client" and err and "connection_denied" in json.dumps(d),
              f"it stays away and is told why, the other one stays ({d})")
        check(c1.call_tool("get_status")[1] is False, "the first one still works")
        check(item(A, "aiDisconnectAll", "it.enabled") is True, "Disconnect all enabled")
        shot("client")
        click(A, "aiDisconnectAll")
        wait_until(lambda: A.eval("AiControl.clientCount") == 0, 5, "Disconnect all drops the client")
        time.sleep(3)
        check(A.eval("AiControl.clientCount") == 0, "... and it stays away")
        c1 = relay(A, "settings-client")   # started again; allowed before in this run
        wait_until(lambda: A.eval("AiControl.clientCount") == 1, 15, "a client started again connects")

        # ---- d
        log("== d: read-only")
        check(n_all > 3, f"{n_all} tools in normal mode")
        click(A, "aiReadOnlySwitch", lambda: A.eval("AiControl.readOnly") is True)
        wait_until(lambda: A.eval("AiControl.readOnly") is True, 5, "readOnly on")
        A.settle()
        tools = c1.list_tools()
        ro = [t["name"] for t in tools if not t.get("annotations", {}).get("readOnlyHint")]
        check(0 < len(tools) < n_all and not ro, f"read-only: {len(tools)}/{n_all} tools, all readOnlyHint ({ro})")
        check(A.eval("AiControl.readOnlyForNewWindows") is True, "read-only default for new windows persisted")
        data, is_err, _ = c1.call_tool("undo")
        check(is_err, "edit tool refused in read-only mode")
        click(A, "aiReadOnlySwitch", lambda: A.eval("AiControl.readOnly") is False)
        wait_until(lambda: A.eval("AiControl.readOnly") is False, 5, "readOnly off")
        A.settle()
        check(len(c1.list_tools()) == n_all, "all tools back")

        # ---- e
        log("== e: master switch")
        click(A, "aiMasterSwitch", lambda: not sock_exists(A))
        wait_until(lambda: not sock_exists(A), 10, "socket gone after master off")
        check(A.eval("AiControl.enableForNewWindows") is False and A.eval("AiControl.serverEnabled") is False,
              "master off -> server off")
        check(indicator(A)["v"] is False, f"indicator hidden ({indicator(A)})")
        check(item(A, "aiWindowSwitch", "it.enabled") is False, "per-window switch disabled while master is off")
        shot("master_off")
        # ask switch: turn off, persisted across restart together with master off
        click(A, "aiAskSwitch", lambda: A.eval("AiControl.askBeforeConnect") is False)
        wait_until(lambda: A.eval("AiControl.askBeforeConnect") is False, 5, "ask off")
        c1.close()
        relays.remove(c1)
        A.quit()
        insts.remove(A)

        log("== e/f: restart keeps master off and ask off")
        B = start("B", SETTING_ASK, mcp=False)
        insts.append(B)
        time.sleep(1.5)
        check(B.eval("AiControl.enableForNewWindows") is False and B.eval("AiControl.serverEnabled") is False
              and not sock_exists(B), "restart: master off, server off, no socket")
        check(B.eval("AiControl.askBeforeConnect") is False, "restart: ask-before-connect stays off")
        check(B.eval("aiStatusIndicator.visible") is False, "restart: indicator hidden")
        open_page(B)
        check(checked(B, "aiMasterSwitch") is False and checked(B, "aiAskSwitch") is False, "page reflects persisted state")
        click(B, "aiMasterSwitch", lambda: sock_exists(B))
        wait_until(lambda: sock_exists(B), 10, "socket back after master on")
        check(B.eval("AiControl.serverEnabled") is True and indicator(B)["l"] == "AI", "master on -> server on, indicator 'AI'")
        click(B, "aiAskSwitch", lambda: B.eval("AiControl.askBeforeConnect") is True)
        wait_until(lambda: B.eval("AiControl.askBeforeConnect") is True, 5, "ask on")
        B.quit()
        insts.remove(B)

        # ---- f
        log("== f: ask persisted on, prompt + forget approvals")
        C = start("C", SETTING_ASK)
        insts.append(C)
        check(C.eval("AiControl.askBeforeConnect") is True and C.eval("AiControl.enableForNewWindows") is True,
              "restart: ask on, master on")
        open_page(C)
        c2 = relay(C, "asked-client") if False else None
        c2 = McpStdioClient(relay_cmd("--pid", str(C.pid)), env=relay_env(),
                            stderr_path=os.path.join(OUT_DIR, "mcp_settings_asked.stderr.log"))
        relays.append(c2)
        c2.initialize(name="asked-client")
        wait_until(lambda: C.eval("AiControl.approvalPending") is True, 10, "approval prompt")
        check(C.eval("AiControl.pendingClientName") == "asked-client", "prompt for asked-client")
        C.exec("AiControl.allowPending(); return true;")
        wait_until(lambda: C.eval("AiControl.clientCount") == 1, 10, "client listed after allow")
        check(item(C, "aiApprovedText", "it.text") == "asked-client", "approved list shows asked-client")
        check(item(C, "aiForgetApprovals", "it.enabled") is True, "Forget approvals enabled")
        click(C, "aiForgetApprovals", lambda: C.eval("AiControl.approvedClients.length") == 0)
        wait_until(lambda: item(C, "aiApprovedText", "it.text") == "none (this run)", 5, "approvals forgotten")
        check(C.eval("AiControl.approvedClients.length") == 0, "approvedClients empty")
        shot("approved")
        C.quit()
        insts.remove(C)

        # ---- h
        log("== h: APPIMAGE path")
        fake = os.path.join(mcp_env.RUN_DIR, "My App.AppImage")
        with open(fake, "w") as f:
            f.write("x")
        D = start("D", {"GCS_MCP_ASK": "0", "APPIMAGE": fake})
        insts.append(D)
        check(D.eval("AiControl.binaryPath") == fake, "APPIMAGE path used")
        check(D.eval("AiControl.clientCommand") == f"claude mcp add --scope local gpu-cine-studio -- '{fake}' --mcp",
              f"path with a space is shell-quoted ({D.eval('AiControl.clientCommand')!r})")
        check(json.loads(D.eval("AiControl.clientJson")) == {"command": fake, "args": ["--mcp"]}, "JSON uses APPIMAGE path")
        open_page(D)
        shot("appimage")
        D.quit()
        insts.remove(D)
    except Exception as e:  # noqa: BLE001
        FAILS.append(f"exception: {e!r}")
        log(f"  FAIL exception {e!r}")
        import traceback
        traceback.print_exc()
    finally:
        for c in relays:
            try:
                c.close()
            except Exception:  # noqa: BLE001
                pass
        for i in insts:
            try:
                i.quit()
            except Exception:  # noqa: BLE001
                pass
    log(f"=== {PASSES[0]} passed, {len(FAILS)} failed")
    for f in FAILS:
        log(f"  FAILED: {f}")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
