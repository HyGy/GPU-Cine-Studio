#!/usr/bin/env python3
"""The notice about a newer release, against a release list of our own on this
machine (a test run never asks GitHub).

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import http.server
import json
import os
import sys
import threading

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_render as R  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402

check, wait_until = R.check, R.wait_until
PAGES = "https://github.com/HyGy/GPU-Cine-Studio/releases/tag/"
answer = {"body": b"[]", "code": 200, "asked": [], "headers": {}}


class Server(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        answer["asked"].append(self.path)
        answer["headers"] = dict(self.headers)
        self.send_response(answer["code"])
        self.end_headers()
        self.wfile.write(answer["body"])

    def log_message(self, *a):
        pass


def rel(tag, **kw):
    return dict({"tag_name": tag, "html_url": PAGES + tag, "body": "notes of " + tag, "draft": False, "prerelease": True}, **kw)


def main():
    api = GcsApi(timeout=60)
    api.wait_for("!!editingWorkspaceLoader.item", 60)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{srv.server_port}/releases"
    state = lambda: api.eval("[Updates.state, Updates.notice, Updates.version]")

    check("a test run asks nobody at the start", state() == ["", False, ""], {"state": state()})

    def ask(releases, own="20261201", how="check", code=200):
        answer.update(body=json.dumps(releases).encode() if not isinstance(releases, bytes) else releases, code=code)
        n = len(answer["asked"])
        api.exec(f"Updates.setForTests({json.dumps(url)}, {json.dumps(own)}); Updates.{how}(); return true;")
        api.wait_for("Updates.state !== 'checking'", 20)
        settle()
        return len(answer["asked"]) - n

    ask([rel("v20261210-alpha"), rel("v20270101.2"), rel("v20270101"), rel("v20280101", draft=True), rel("nightly"),
         rel("v20290101", html_url="https://example.com/x")])
    check("newest release, no draft, no other tag, no other site", state() == ["available", True, "v20270101.2"], {"state": state()})
    sent = {k.lower(): v for k, v in answer["headers"].items()}
    check("nothing personal is sent", sent.get("user-agent") == "gpu-cine-studio" and "cookie" not in sent
          and set(sent) <= {"host", "user-agent", "accept", "accept-encoding", "accept-language", "connection"}, {"headers": sent})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("update_notice.png")

    # the real buttons
    def click(win, name):
        x, y = api.eval("(function(){function G(o){if(!o)return null;if(o.objectName===%s)return o;var c=o.children||[];"
                        "for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}"
                        " var d=G(%s.contentItem); var p=d.mapToGlobal(d.width/2,d.height/2); return [p.x,p.y]})()" % (json.dumps(name), win))
        C.click(api, x, y)
        settle()
    click("root", "updateDetails")
    api.wait_for("updateDialog.visible", 10)
    settle()
    check("details: the notes", api.eval("Updates.notes") == "notes of v20270101.2", {})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("update_dialog.png")
    click("updateDialog", "updateSkip")
    check("skip: window closed, no notice", api.eval("updateDialog.visible") is False and state()[1] is False, {"state": state()})
    asked = ask([rel("v20270101.2")], how="checkAtStart")
    check("next start on the same day: not asked again, still skipped", asked == 0 and state()[:2] == ["available", False],
          {"asked": asked, "state": state()})
    ask([rel("v20270102")])
    check("a newer one than the skipped is announced", state() == ["available", True, "v20270102"], {"state": state()})
    click("root", "updateLater")
    check("Later: gone for now", state()[1] is False, {"state": state()})
    asked = ask([], how="checkAtStart")
    check("... back at the next start", asked == 0 and state() == ["available", True, "v20270102"], {"state": state()})
    asked = ask([], own="20270102", how="checkAtStart")
    check("after the update: no notice", state()[:2] == ["current", False], {"state": state()})

    api.exec("Backend.setSetting('update/lastCheck', '2020-01-01T00:00:00Z'); return true;")
    asked = ask([rel("v20270103")], how="checkAtStart")
    check("a day later: asked again", asked == 1 and state() == ["available", True, "v20270103"], {"asked": asked, "state": state()})
    api.exec("Backend.setSetting('update/lastCheck', '2020-01-01T00:00:00Z'); Updates.enabled = false; return true;")
    asked = ask([rel("v20270104")], how="checkAtStart")
    check("switched off: not asked, no notice", asked == 0 and state()[1] is False, {"asked": asked, "state": state()})
    api.exec("Updates.enabled = true; return true;")

    for what, body, code in (("not JSON", b"<html>", 200), ("refused by the server", b"{}", 403), ("huge", b"[" + b" " * 3000000 + b"]", 200)):
        ask(body, code=code)
        check(f"{what}: fails quietly", state()[:2] == ["failed", False], {"state": state()})
    srv.shutdown()
    srv.server_close()
    api.exec(f"Updates.setForTests({json.dumps(url)}, '20261201'); Updates.check(); return true;")
    api.wait_for("Updates.state !== 'checking'", 20)
    check("no network: fails quietly", state()[:2] == ["failed", False], {"state": state()})
    api.exec("updateDialog.present(false); return true;")
    settle()
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("update_failed.png")
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
