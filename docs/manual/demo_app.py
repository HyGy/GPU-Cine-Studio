"""Starts GPU Cine Studio for the manual's pictures: on an invisible display of
its own, with a throwaway home folder, without sound, on a demo project made of
the footage of demo_media.py. Helpers to work in it with the real mouse, and to
cut pictures out of the display.

Everything lives in DEMO (a neutral path, because the program shows paths).
"""
import json
import os
import shutil
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.append(os.path.join(ROOT, "tests", "ui"))
from gcs_api import GcsApi, settle  # noqa: E402

DEMO = os.environ.get("GCS_MANUAL_DEMO", "/tmp/demo")
MARK = os.path.join(DEMO, ".gcs-manual")
HOME, RUN, PROJECTS, FOOTAGE = (os.path.join(DEMO, d) for d in ("home", "run", "projects", "footage"))
SOCKET = os.path.join(RUN, "api.sock")
SCREEN = (2300, 1400)
P, E, S = "root.timelinePanelRef", "editingWorkspaceLoader.item.timelineEngine", "root.timelineStoreRef"
SM, CL = "editingWorkspaceLoader.item.sourceMonitor", "editingWorkspaceLoader.item.colourLayout"
J = json.dumps

TOP = "(function(){var p=root.contentItem; while(p.parent)p=p.parent; return p})()"      # with menus and dialogs
FIND = ("function F(o,n,v,d){if(!o||d>60)return null; if(o.objectName===n&&(!v||o.visible))return o; var c=(o.data&&o.data.length?o.data:o.children)||[];"
        "for(var i=0;i<c.length;i++){var r=F(c[i],n,v,d+1);if(r)return r}"
        "if(o.contentItem){var q=F(o.contentItem,n,v,d+1);if(q)return q} return null}")
TEXT = ("function T(o,t,d){if(!o||d>60||o.visible===false)return null; if(o.text===t&&o.width>0&&o.mapToGlobal)return o; var c=o.children||[];"
        "for(var i=0;i<c.length;i++){var r=T(c[i],t,d+1);if(r)return r} return null}")


def gst_prefix():
    """The project's own GStreamer (a git worktree uses the main checkout's)."""
    if os.environ.get("GCS_GST_PREFIX"):
        return os.environ["GCS_GST_PREFIX"]
    common = subprocess.run(["git", "-C", ROOT, "rev-parse", "--path-format=absolute", "--git-common-dir"], capture_output=True, text=True).stdout.strip()
    for base in (ROOT, os.path.dirname(common)):
        if os.path.isdir(os.path.join(base, "gstreamer", "install")):
            return os.path.join(base, "gstreamer", "install")
    raise SystemExit("gstreamer/install is missing: scripts/build-gstreamer.sh makes it")


def demo_folder():
    if os.path.exists(DEMO) and not os.path.exists(MARK):
        raise SystemExit(DEMO + " exists and is not ours - set GCS_MANUAL_DEMO")
    os.makedirs(DEMO, exist_ok=True)
    with open(MARK, "w") as f:
        f.write("GPU Cine Studio manual: demo project, may be deleted\n")


class App:
    """The running program (or, with attach=True, one that a --serve call keeps)."""

    def __init__(self, build="", attach=False):
        self.procs = []
        if attach:
            self.display = open(os.path.join(RUN, "display")).read()
        else:
            self.start(build or os.environ.get("GCS_BUILD_DIR", os.path.join(ROOT, "build-tests", "app")))
        self.api = GcsApi(socket_path=SOCKET, timeout=120)

    # --- start and stop
    def start(self, build):
        with open("/proc/mounts") as f:
            if f" {DEMO}/" in f.read():
                sys.exit(f"something is mounted below {DEMO} - unmount it first (nothing was deleted)")
        for d in (HOME, RUN, PROJECTS, os.path.join(DEMO, "opt")):
            shutil.rmtree(d, ignore_errors=True)
        conf = os.path.join(HOME, ".config", "gpu-cine-studio")
        for d in (conf, RUN, PROJECTS, os.path.join(DEMO, "opt"), os.path.join(HOME, "tmp")):
            os.makedirs(d)
        os.chmod(RUN, 0o700)
        with open(os.path.join(conf, "gpu-cine-studio.conf"), "w") as f:
            f.write("[autosave]\nenabled=false\n[update]\nenabled=false\n")
        exe = os.path.join(DEMO, "opt", "gpu-cine-studio")       # its path is shown in Settings > AI
        shutil.copy2(os.path.join(build, "gpu-cine-studio"), exe)

        n = 140
        while os.path.exists(f"/tmp/.X11-unix/X{n}"):
            n += 1
        self.display = f":{n}"
        lib = next(d for d in (os.path.join(gst_prefix(), "lib", "x86_64-linux-gnu"), os.path.join(gst_prefix(), "lib64"), os.path.join(gst_prefix(), "lib"))
                   if os.path.exists(os.path.join(d, "libgstreamer-1.0.so.0")))
        if "gcs_null" not in subprocess.run(["pactl", "list", "short", "sinks"], capture_output=True, text=True).stdout:
            subprocess.run(["pactl", "load-module", "module-null-sink", "sink_name=gcs_null"], capture_output=True)
        real = os.path.expanduser("~")
        rt = os.environ.get("XDG_RUNTIME_DIR", f"/run/user/{os.getuid()}")
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("GCS_", "GST_", "GES_", "QT_", "QML", "XDG_", "SSH_")) and k not in ("LANGUAGE", "WAYLAND_DISPLAY", "XAUTHORITY", "LD_LIBRARY_PATH")}
        env.update({
            "DISPLAY": self.display, "HOME": HOME, "TMPDIR": os.path.join(HOME, "tmp"), "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8",
            "XDG_CONFIG_HOME": os.path.join(HOME, ".config"), "XDG_DATA_HOME": os.path.join(HOME, ".local", "share"),
            "XDG_CACHE_HOME": os.path.join(HOME, ".cache"), "XDG_RUNTIME_DIR": RUN, "XDG_SESSION_TYPE": "x11",
            "PULSE_SERVER": f"unix:{rt}/pulse/native", "PULSE_COOKIE": os.path.join(real, ".config", "pulse", "cookie"), "PULSE_SINK": "gcs_null",
            "LD_LIBRARY_PATH": lib, "GST_PLUGIN_SYSTEM_PATH_1_0": os.path.join(lib, "gstreamer-1.0"), "GST_PLUGIN_PATH": "",
            "GST_REGISTRY_1_0": os.path.join(RUN, "gst-registry.bin"),
            "GCS_TEST_API": "1", "GCS_TEST_API_SOCKET": SOCKET, "GCS_CRASH_NO_CORE": "1"})
        self.env = env
        log = open(os.path.join(RUN, "log.txt"), "w")
        run = lambda *a: self.procs.append(subprocess.Popen(a, env=env, stdout=log, stderr=log, cwd=DEMO)) or self.procs[-1]  # noqa: E731
        run("Xvfb", self.display, "-screen", "0", "%dx%dx24" % SCREEN, "-nolisten", "tcp")
        time.sleep(1)
        run("openbox")
        time.sleep(1)
        # a session bus of its own that starts no services (no portals, no gvfs: they would outlive the program)
        bus = os.path.join(RUN, "bus.conf")
        with open(bus, "w") as f:
            f.write('<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">'
                    f"<busconfig><type>session</type><listen>unix:dir={RUN}</listen><auth>EXTERNAL</auth><policy context='default'>"
                    "<allow send_destination='*' eavesdrop='true'/><allow eavesdrop='true'/><allow own='*'/></policy></busconfig>")
        run("dbus-run-session", "--config-file=" + bus, "--", exe)
        with open(os.path.join(RUN, "display"), "w") as f:
            f.write(self.display)

    def stop(self):
        try:
            self.api.quit()
        except Exception:
            pass
        try:
            self.procs[-1].wait(20)      # the program and its bus end by themselves
        except subprocess.TimeoutExpired:
            pass
        for p in reversed(self.procs):
            if p.poll() is None:
                p.send_signal(signal.SIGTERM)
        for p in self.procs:
            try:
                p.wait(10)
            except subprocess.TimeoutExpired:
                p.kill()
        # dbus-run-session can leave its bus: the one with this folder's config is ours
        for pid in filter(str.isdigit, os.listdir("/proc")):
            try:
                with open(f"/proc/{pid}/cmdline", "rb") as f:
                    if f.read().split(b"\0")[-2:-1] == [os.path.join(RUN, "bus.conf").encode()]:
                        os.kill(int(pid), signal.SIGTERM)
            except (OSError, ValueError):
                pass

    # --- talking to it
    def eval(self, js):
        return self.api.eval(js)

    def do(self, js):
        r = self.api.exec(js + "; return true;")
        settle()
        return r

    def tool(self, _tool, **args):
        r = self.api.tool(_tool, args)
        if not r.get("ok", True):
            raise RuntimeError(_tool + ": " + J(r.get("error")))
        settle()
        return r

    def wait(self, js, timeout=60):
        return self.api.wait_for(js, timeout)

    def ready(self):
        """The preview shows what it should."""
        settle()
        end = time.time() + 60
        while self.eval(f"!{E} || {E}.previewSettled()") is not True:
            if time.time() > end:
                raise TimeoutError("preview")
            time.sleep(0.05)
        settle()

    def seek(self, seconds):
        self.do(f"{E}.seek({round(seconds * 1000)})")
        self.wait(f"Math.abs({E}.position - {round(seconds * 1000)}) < 60")
        self.ready()

    def workspace(self, name):
        self.do(f"root.currentWorkspace = {J(name)}")
        self.ready()
        time.sleep(0.4)

    def size(self, w, h):
        """The program's window."""
        self.do(f"root.showNormal(); root.x = 40; root.y = 40; root.width = {w}; root.height = {h}")
        time.sleep(0.5)
        settle()

    def on(self, name, js, under=TOP):
        """What js says about the visible object o with this objectName."""
        return self.eval("(function(){" + FIND + f" var o=F({under},{J(name)},true,0); " + js + "})()")

    # --- where things are, on the display: (x, y, w, h)
    def rect(self, name, under=TOP, visible=True):
        """By objectName."""
        r = self.eval(f"(function(){{{FIND} var o=F({under},{J(name)},{'true' if visible else 'false'},0); if(!o)return null; var p=o.mapToGlobal(0,0); return [p.x,p.y,o.width,o.height]}})()")
        if r is None:
            raise LookupError("no visible " + name)
        return [round(v) for v in r]

    def text(self, text, under=TOP):
        """By the text shown."""
        r = self.eval(f"(function(){{{TEXT} var o=T({under},{J(text)},0); if(!o)return null; var p=o.mapToGlobal(0,0); return [p.x,p.y,o.width,o.height]}})()")
        if r is None:
            raise LookupError("no visible text " + text)
        return [round(v) for v in r]

    def item(self, js):
        r = self.eval(f"(function(){{var o={js}; if(!o)return null; var p=o.mapToGlobal(0,0); return [p.x,p.y,o.width,o.height]}})()")
        if r is None:
            raise LookupError(js)
        return [round(v) for v in r]

    def window(self, js="root"):
        """A window of the program, without the frame around it."""
        return [round(v) for v in self.eval(f"[{js}.x, {js}.y, {js}.width, {js}.height]")]

    # --- mouse and keyboard
    def xdo(self, *a):
        subprocess.run(["xdotool", *map(str, a)], env=dict(os.environ, DISPLAY=self.display), check=True)

    def move(self, x, y):
        self.xdo("mousemove", round(x), round(y))
        time.sleep(0.03)

    def click(self, r, button=1, fx=0.5, fy=0.5, n=1):
        self.move(r[0] + r[2] * fx, r[1] + r[3] * fy)
        self.xdo("click", "--repeat", n, "--delay", 60, button)
        settle()

    def hover(self, r, fx=0.5, fy=0.5):
        self.move(r[0] + r[2] * fx - 2, r[1] + r[3] * fy)
        self.move(r[0] + r[2] * fx, r[1] + r[3] * fy)
        settle()

    def drag(self, a, b, drop=True):
        self.move(*a)
        self.xdo("mousedown", 1)
        for i in range(1, 13):
            self.move(a[0] + (b[0] - a[0]) * i / 12, a[1] + (b[1] - a[1]) * i / 12)
            time.sleep(0.02)
        self.move(b[0] + 2, b[1])
        self.move(*b)
        settle()
        if drop:
            self.xdo("mouseup", 1)
            settle()

    def away(self):
        """The mouse out of the way (the display is larger than the window)."""
        self.move(SCREEN[0] - 2, SCREEN[1] - 2)
        settle()

    def key(self, *keys):
        self.xdo("key", *keys)
        settle()

    # --- pictures
    def grab(self, box=None):
        """A Pillow picture of the display, or of box (x, y, w, h)."""
        from PIL import Image
        raw = os.path.join(RUN, "grab.png")
        subprocess.run(["import", "-window", "root", raw], env=dict(os.environ, DISPLAY=self.display), check=True)
        im = Image.open(raw).convert("RGB")
        if box:
            x, y, w, h = box
            im = im.crop((max(0, x), max(0, y), min(im.width, x + w), min(im.height, y + h)))
        return im
