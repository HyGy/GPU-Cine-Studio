"""The Objects tab of Logging with the ball movie of test_app_mask_track.py, for the tests of it."""
import json
import math
import os

import ai_fixture as F
from clip_common import R, settle
from test_app_grade_keyframes import click, inside

J = json.dumps
S, O, LW = "root.objectTask", "root.objects", "loggingWorkspaceLoader.item"
PN, MON = inside(LW, "loggingObjectsPanel"), inside(LW, "loggingObjectMonitor")
E = f"{MON}.engine"
PIC = inside(MON, "maskOverlayMouse")


class Page:
    def __init__(self, api, movie, size):
        self.api, self.movie, self.file, (self.w, self.h) = api, movie, J(movie), size

    def open(self):
        api = self.api
        api.exec(f"Backend.projectBinModel.addFile({self.file}); return true;")
        R.wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({self.file})") != "", 30, "import")
        self.item = api.eval(f"Backend.projectBinModel.itemIdForPath({self.file})")
        R.wait_until(lambda: "25" in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(self.item)}).frameRate")), 60, "metadata")
        self.show()

    def show(self):
        self.api.exec(f"root.openInLogging({J(self.item)}, 2, 0); return true;")
        R.wait_until(lambda: self.api.eval(f"{PN}.file") == self.movie and self.api.eval(f"{PN}.seconds") > 7, 30, "the clip in Logging")
        settle()

    def p(self, name, what="visible"):
        return self.api.eval(f"{inside(PN, name)}.{what}")

    def note(self):
        return self.p("objectNote", "text")

    def push(self, name):
        click(self.api, inside(PN, name))
        settle()

    def seek(self, t):
        self.api.exec(f"{PN}.seekRequested({t}); return true;")
        R.wait_until(lambda: abs(self.api.eval(f"{PN}.position") - t) < 0.03 and self.api.eval(f"{E}.isBusy()") is False, 20, "the picture")
        settle()

    def idle(self):
        api = self.api
        R.wait_until(lambda: api.eval("ObjectMask.asked.length") == 0 and all(s["error"] or api.eval(f"ObjectMask.has({J(s['file'])})") for s in self.mask()["shots"]), 60, "the model")
        settle()

    def on(self, x, y, button=1):
        """a click on the picture, 0..1"""
        click(self.api, MON, button, x, y)

    def id(self):
        return self.api.eval(f"{PN}.objectId")

    def mask(self):
        return self.api.eval(f"{S}.mask({self.file}, {J(self.id())})")

    def undo(self):
        self.push("objectUndo")
        self.idle()

    def ranges(self):
        return [(round(r["from"], 2), round(r["to"], 2)) for r in self.api.eval(f"{O}.ranges({PN}.object)")]

    def tracks(self):
        return self.api.eval(f"{O}.tracks({PN}.object)")

    def extent(self, t):
        name = self.api.eval(f"{S}.nameAt({self.file}, {J(self.id())}, {t})")
        return self.api.eval(f"ObjectMask.extent({J(name)})") if name else None

    def off_ball(self, centre, radius, *times):
        bad = {}
        for t in times:
            e, (cx, cy) = self.extent(t) or {}, centre(t)
            x, y = (e.get("x", 0) + e.get("w", 0) / 2) * self.w, (e.get("y", 0) + e.get("h", 0) / 2) * self.h
            if abs(e.get("share", 0) * self.w * self.h / (math.pi * radius ** 2) - 1) > 0.12 or math.hypot(x - cx, y - cy) > 3:
                bad[t] = {"mask": e, "ball": (cx, round(cy, 1))}
        return bad

    def track(self, button="objectTrack", during=None, timeout=120):
        n = self.api.eval(f"{S}.done")
        click(self.api, inside(PN, button))
        if during:
            during()
        R.wait_until(lambda: self.api.eval(f"{S}.done") > n, timeout, "the end of the tracking")
        settle()
