#!/usr/bin/env python3
"""GPU Cine Studio test runner. Use it through tests/run_tests.sh (--help).

The list of tests is tests/manifest.py; this file only runs them.
"""
import argparse
import datetime
import difflib
import fcntl
import glob
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS_DIR = os.path.dirname(HERE)
ROOT = os.path.dirname(TESTS_DIR)
sys.path.insert(0, TESTS_DIR)
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True

import fixtures  # noqa: E402
from manifest import ALIASES, SETS, TESTS  # noqa: E402

BUILD_ROOT = os.environ.get("GCS_TEST_BUILD_ROOT") or os.path.join(ROOT, "build-tests")     # (another one: while somebody uses the program in it)
RESULTS_ROOT = os.path.join(ROOT, "test_results")
FIRST_DISPLAY, LAST_DISPLAY = 120, 199
TAG_VAR = "GCS_RUNNER_TAG"

stopping = threading.Event()
print_lock = threading.Lock()


def say(text=""):
    with print_lock:
        print(text, flush=True)


def colour(text, code):
    return f"\033[{code}m{text}\033[0m" if sys.stdout.isatty() else text


COLOURS = {"PASS": "32", "FAIL": "31", "TIMEOUT": "31", "SKIP": "33", "STOPPED": "33", "NOT RUN": "33"}


def duration(seconds):
    if seconds is None:
        return "-"
    if seconds < 60:
        return f"{seconds:.1f}s"
    return f"{int(seconds) // 60}m{int(seconds) % 60:02d}s"


# -- selection ---------------------------------------------------------------

class Job:
    def __init__(self, test, mode, part=None, repeat=0):
        self.test, self.mode, self.part, self.repeat = test, mode, part, repeat
        name = test["id"]
        if len(test["modes"]) > 1:
            name += ":" + mode
        if part:
            name += "/" + part
        if repeat:
            name += f"#{repeat}"
        self.name = name
        self.file = re.sub(r"[^A-Za-z0-9._#-]+", "_", name)
        self.mode_label = {"gl": "GL", "cpu": "CPU", "none": "-"}[mode]
        self.status = "NOT RUN"
        self.seconds = None
        self.checks = ""
        self.failure = ""


def steps_of(test, mode):
    steps = test["steps"]
    return steps[mode] if isinstance(steps, dict) else steps


def parts_label(test):
    if test["parts"] == "functions":
        return "<QtTest function name>"
    return ", ".join(test["parts"])


def suggest(word, names):
    near = difflib.get_close_matches(word, names, n=5, cutoff=0.4)
    near += [n for n in names if word in n and n not in near][:5]
    return near


class UsageError(Exception):
    pass


def select(tokens, mode_filter, include_all):
    by_id = {t["id"]: t for t in TESTS}
    groups = {}
    for t in TESTS:
        groups.setdefault(t["group"], []).append(t)
    wanted = []  # (test, mode or None, part)
    if not tokens:
        wanted = [(t, None, None) for t in TESTS if include_all or t["default"]]
    for token in tokens:
        name, _, part = token.partition("/")
        name, _, mode = name.partition(":")
        if mode and mode not in ("gl", "cpu"):
            raise UsageError(f"'{token}': the mode after ':' is gl or cpu")
        if name in SETS and not part:
            wanted += [(by_id[i], mode or None, None) for i in SETS[name]]
        elif name in by_id:
            test = by_id[name]
            if mode and mode not in test["modes"]:
                raise UsageError(f"'{name}' has no {mode} mode (it has: {', '.join(test['modes'])})")
            if part and test["parts"] != "functions" and part not in test["parts"]:
                if not test["parts"]:
                    raise UsageError(f"'{name}' has no sub-tests")
                near = suggest(part, list(test["parts"])) or list(test["parts"])
                raise UsageError(f"'{name}' has no sub-test '{part}'. Did you mean: {', '.join(near)}")
            wanted.append((test, mode or None, part or None))
        elif ALIASES.get(name, name) in groups and not part:
            members = groups[ALIASES.get(name, name)]
            chosen = [t for t in members if include_all or t["default"]] or members
            wanted += [(t, mode or None, None) for t in chosen if not mode or mode in t["modes"]]
        else:
            names = list(by_id) + list(SETS) + list(groups) + list(ALIASES)
            near = suggest(name, names)
            hint = f" Did you mean: {', '.join(near)}?" if near else ""
            raise UsageError(f"There is no test or group called '{name}'.{hint}\n"
                             "Run tests/run_tests.sh --list to see all names.")
    jobs, seen = [], set()
    for test, mode, part in wanted:
        for m in test["modes"]:
            if mode and m != mode:
                continue
            if mode_filter != "both" and len(test["modes"]) > 1 and not mode and m != mode_filter:
                continue
            key = (test["id"], m, part)
            if key not in seen:
                seen.add(key)
                jobs.append(Job(test, m, part))
    return jobs


def list_tests():
    groups = []
    for t in TESTS:
        if t["group"] not in groups:
            groups.append(t["group"])
    for g in groups:
        other = [a for a, target in ALIASES.items() if target == g]
        say(f"\nGROUP {g}" + (f"  (also: {', '.join(other)})" if other else ""))
        for t in (t for t in TESTS if t["group"] == g):
            flags = []
            if len(t["modes"]) > 1:
                flags.append("GL and CPU")
            if t["alone"]:
                flags.append("runs alone")
            if not t["default"]:
                flags.append("only when named")
            say(f"  {t['id']:24} {t['title']}" + (f"  [{', '.join(flags)}]" if flags else ""))
            say(f"  {'':24} {t['description']}")
            if t["parts"]:
                text = parts_label(t)
                say(f"  {'':24} sub-tests: {t['id']}/<name>, names: {text}")
    for name, ids in SETS.items():
        say(f"\nSET {name}: {', '.join(ids)}")
    say(f"\n{len(TESTS)} tests. A test with 'GL and CPU' runs twice; pick one as name:gl or name:cpu.")


# -- processes ---------------------------------------------------------------

def tagged_pids(tag):
    """Processes started by us for this tag (found by their environment)."""
    needle = f"{TAG_VAR}={tag}".encode() + b"\0"
    found = []
    for entry in os.listdir("/proc"):
        if not entry.isdigit() or int(entry) == os.getpid():
            continue
        try:
            with open(f"/proc/{entry}/environ", "rb") as f:
                if needle in f.read() + b"\0":
                    found.append(int(entry))
        except OSError:
            pass
    return found


def signal_group(proc, sig):
    try:
        os.killpg(proc.pid, sig)
    except (ProcessLookupError, PermissionError):
        pass


def run_process(cmd, log, env, cwd, timeout, tag, poll=None):
    """Runs cmd in its own process group. Returns (exit code, 'ok'|'timeout'|
    'stopped'). Everything it started is gone when this returns."""
    proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                            env=env, cwd=cwd, start_new_session=True)
    deadline = time.monotonic() + timeout
    why = "ok"
    while proc.poll() is None:
        if poll:
            poll()
        if stopping.is_set():
            why = "stopped"
        elif time.monotonic() > deadline:
            why = "timeout"
        if why != "ok":
            signal_group(proc, signal.SIGTERM)
            try:
                proc.wait(10)
            except subprocess.TimeoutExpired:
                signal_group(proc, signal.SIGKILL)
                proc.wait()
            break
        time.sleep(0.1)
    signal_group(proc, signal.SIGKILL)
    for pid in tagged_pids(tag):
        try:
            os.kill(pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass
    if poll:
        poll()
    return proc.returncode, why


class Display:
    """A free X display number, reserved against other runners."""

    def __enter__(self):
        abstract = open("/proc/net/unix").read()
        for n in range(FIRST_DISPLAY, LAST_DISPLAY + 1):
            if os.path.exists(f"/tmp/.X{n}-lock") or os.path.exists(f"/tmp/.X11-unix/X{n}") \
                    or re.search(rf"@/tmp/\.X11-unix/X{n}$", abstract, re.M):
                continue
            try:
                fd = os.open(f"/tmp/gcs-test-display-{n}.lock", os.O_CREAT | os.O_RDWR, 0o666)
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except OSError:
                continue
            self.fd, self.name = fd, f":{n}"
            return self.name
        raise RuntimeError(f"no free X display between :{FIRST_DISPLAY} and :{LAST_DISPLAY}")

    def __exit__(self, *exc):
        os.close(self.fd)


# -- prerequisites -----------------------------------------------------------

def find_gst_prefix():
    """gstreamer/install of this checkout, or of the main checkout when this is
    a git worktree without its own."""
    candidates = [os.path.join(ROOT, "gstreamer", "install")]
    try:
        common = subprocess.run(["git", "-C", ROOT, "rev-parse", "--path-format=absolute", "--git-common-dir"],
                                capture_output=True, text=True, check=True).stdout.strip()
        candidates.append(os.path.join(os.path.dirname(common), "gstreamer", "install"))
    except (OSError, subprocess.CalledProcessError):
        pass
    for c in candidates:
        if glob.glob(os.path.join(c, "lib*", "**", "libgstreamer-1.0.so.0"), recursive=True):
            return os.path.realpath(c)
    return None


def null_sink():
    """Make sure the silent PulseAudio sink exists."""
    def exists():
        out = subprocess.run(["pactl", "list", "short", "sinks"], capture_output=True, text=True, timeout=10)
        return any(line.split("\t")[1:2] == ["gcs_null"] for line in out.stdout.splitlines())
    try:
        if exists():
            return True
        subprocess.run(["pactl", "load-module", "module-null-sink", "sink_name=gcs_null",
                        "sink_properties=device.description=gcs_null"], capture_output=True, timeout=10)
        return exists()
    except (OSError, subprocess.TimeoutExpired):
        return False


class Machine:
    """What this computer has; every answer is None (fine) or the reason why
    a test that needs it is skipped."""

    def __init__(self):
        self.gst = find_gst_prefix()
        nvidia = os.path.exists("/usr/share/glvnd/egl_vendor.d/10_nvidia.json") and \
            os.path.exists("/dev/nvidiactl")
        mesa = os.path.exists("/usr/share/glvnd/egl_vendor.d/50_mesa.json") and \
            bool(glob.glob("/dev/dri/renderD*"))
        self.hwegl = "gpu-nvidia" if nvidia else "gpu-mesa" if mesa else None
        self.cache = {}

    def tool(self, names, fix):
        missing = [n for n in names if not shutil.which(n)]
        return f"{', '.join(missing)} missing: {fix}" if missing else None

    def module(self, name, fix):
        r = subprocess.run([sys.executable, "-c", f"import {name}"], capture_output=True)
        return f"Python module {name} missing: {fix}" if r.returncode else None

    def check(self, need):
        if need not in self.cache:
            self.cache[need] = getattr(self, "need_" + need.replace("-", "_"))()
        return self.cache[need]

    def need_gst(self):
        return None if self.gst else "no GStreamer in gstreamer/install: run scripts/build-gstreamer.sh"

    def need_toolchain(self):
        return self.tool(["cmake", "cc", "pkg-config"], "sudo apt install cmake build-essential pkg-config")

    def need_display(self):
        return self.tool(["Xvfb", "openbox", "xdotool", "import"],
                         "sudo apt install xvfb openbox xdotool imagemagick")

    def need_ffmpeg(self):
        missing = self.tool(["ffmpeg", "ffprobe"], "sudo apt install ffmpeg")
        if missing:
            return missing
        enc = subprocess.run(["ffmpeg", "-hide_banner", "-encoders"], capture_output=True, text=True).stdout
        if "libx264" not in enc or "libx265" not in enc:
            return "ffmpeg without libx264 / libx265: install a full ffmpeg"
        return None

    def need_audio(self):
        return None if null_sink() else "no silent PulseAudio sink: check that pactl info works (pulseaudio-utils)"

    def need_atspi(self):
        return self.tool(["dbus-run-session"], "sudo apt install dbus") or \
            self.module("pyatspi", "sudo apt install python3-pyatspi")

    def need_numpy(self):
        return self.module("numpy", "sudo apt install python3-numpy")

    def need_gpu(self):
        return None if self.hwegl else "no hardware GPU with EGL found: install the GPU driver"

    need_hw_egl = need_gpu

    def reason(self, job):
        needs = ["gst"]
        kinds = {s["kind"] for s in steps_of(job.test, job.mode)}
        if kinds & {"app", "api", "atspi", "mcp", "unit"} or job.test["build"]:
            needs.append("toolchain")
        if kinds & {"app", "api", "atspi", "mcp"}:
            needs += ["display", "ffmpeg", "audio"]
        if "atspi" in kinds:
            needs.append("atspi")
        needs += list(job.test["needs"])
        part = job.part or ""
        if part == "gpu-nvidia" and not os.path.exists("/dev/nvidiactl"):
            return "no NVIDIA GPU on this computer"
        for need in needs:
            why = self.check(need)
            if why:
                return why
        return None


# -- build -------------------------------------------------------------------

def targets_of(job):
    kinds = {s["kind"] for s in steps_of(job.test, job.mode)}
    targets = set(job.test["build"])
    if kinds & {"app", "api", "atspi", "mcp", "unit"}:
        targets.add("app")
    return targets


def build_env(machine):
    env = dict(os.environ)
    for k in list(env):
        if k.startswith(("GCS_", "RE_", "GST_")) or k == "LD_LIBRARY_PATH":
            del env[k]
    env["GCS_GST_PREFIX"] = machine.gst
    return env


def build(target, machine, log, tag):
    """Returns True on success."""
    env = build_env(machine)
    env[TAG_VAR] = tag
    out = os.path.join(BUILD_ROOT, target)
    if target == "app":
        commands = [["cmake", "-S", ROOT, "-B", out, f"-DGCS_GST_PREFIX={machine.gst}", "-DGCS_BUILD_TESTS=ON"],
                    ["cmake", "--build", out, "-j", str(os.cpu_count() or 4)]]
    elif target == "equiv":
        env["GCS_EQUIV_OUT"] = out
        commands = [[os.path.join(TESTS_DIR, "gpu_equiv", "build.sh")]]
    elif target == "wipe":
        env["GCS_WIPE_OUT"] = out
        commands = [[os.path.join(TESTS_DIR, "wipe_equiv", "build.sh")]]
    else:
        env["GCS_RENDER_EQUIV_OUT"] = out
        commands = [[os.path.join(TESTS_DIR, "render_equiv", "build.sh")]]
    for cmd in commands:
        log.write("+ " + " ".join(cmd) + "\n")
        log.flush()
        code, why = run_process(cmd, log, env, ROOT, 3600, tag)
        if code != 0 or why != "ok":
            return False
    return True


def binary_of(target):
    return os.path.join(BUILD_ROOT, target, {"app": "gpu-cine-studio", "equiv": "equiv",
                                             "wipe": "wipe_equiv", "ges": "ges_render"}[target])


# -- running one test --------------------------------------------------------

class Run:
    """One invocation of the runner."""

    def __init__(self, machine, results, work, watch=False, verbose=False):
        self.machine, self.results, self.work = machine, results, work
        self.watch, self.verbose = watch, verbose or watch
        self.media = os.path.join(BUILD_ROOT, "media")
        self.counter = 0
        self.lock = threading.Lock()
        self.broken = {}  # build target -> log file

    def environment(self, job, jobdir, tag):
        env = dict(os.environ)
        for k in list(env):
            if k.startswith(("GCS_", "RE_", "PP_", "GG_", "GST_")) or k in (
                    "DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "LD_LIBRARY_PATH", "QT_QPA_PLATFORM",
                    "QT_PLUGIN_PATH", "QML_IMPORT_PATH", "XDG_CONFIG_HOME", "UI_TEST_SHARED_DISPLAY"):
                del env[k]
        real_home = os.path.expanduser("~")
        home = os.path.join(jobdir, "home")
        for d in (home, os.path.join(jobdir, "tmp"), os.path.join(jobdir, "out")):
            os.makedirs(d, exist_ok=True)
        cookie = os.path.join(real_home, ".config", "pulse", "cookie")
        if os.path.exists(cookie):
            env["PULSE_COOKIE"] = cookie
        env.setdefault("PYTHONUSERBASE", os.path.join(real_home, ".local"))
        env.update({
            TAG_VAR: tag, "HOME": home, "TMPDIR": os.path.join(jobdir, "tmp"),
            
            # Kept between runs, like a normal user's ~/.cache: with an empty one
            # every test compiles all shaders again and some previews time out.
            "XDG_CACHE_HOME": os.path.join(BUILD_ROOT, "cache"),
            "XDG_DATA_HOME": os.path.join(home, ".local/share"),
            "XDG_CONFIG_HOME": os.path.join(home, ".config"), "XDG_SESSION_TYPE": "x11",
            "PULSE_SINK": "gcs_null", "PYTHONUNBUFFERED": "1", "PYTHONDONTWRITEBYTECODE": "1",
            "GCS_CRASH_NO_CORE": "1", "GCS_GST_PREFIX": self.machine.gst,
            "GCS_GST_EXTRA_PLUGINS": os.environ.get("GCS_GST_EXTRA_PLUGINS", ""),
            "GCS_BUILD_DIR": os.path.join(self.work, "bin"),
            "GCS_TEST_OUT_DIR": os.path.join(jobdir, "out"),
            "GCS_RENDER_EQUIV_OUT": os.path.join(jobdir, "out"),
            "GCS_EQUIV_OUT": os.path.join(BUILD_ROOT, "equiv"),
            "GCS_WIPE_OUT": os.path.join(BUILD_ROOT, "wipe"),
            "GCS_SCREENSHOT_DIR": os.path.join(jobdir, "out"),
            "GST_REGISTRY_1_0": os.path.join(jobdir, "out", "gst-registry.bin"),
            "RE_SCREENSHOT": os.path.join(jobdir, "out", "test_screenshot.png"),
            "RE_FX_MEDIA": os.path.join(self.media, "fx"), "PP_MEDIA": os.path.join(self.media, "pp"),
        })
        if job.mode != "none":
            env["GCS_GL_TIMELINE"] = "0" if job.mode == "cpu" else "1"
        return env

    def command(self, job, step, env, jobdir):
        """(command, cwd) of one step; adds the step's environment to env."""
        fill = {"root": ROOT, "media": self.media, "work": jobdir, "hwegl": self.machine.hwegl}
        args = list(step["args"])
        if job.part and job.test["parts"] == "functions":
            args = [job.part]
        elif job.part:
            args = job.test["parts"][job.part]
        args = [a.format(**fill) for a in args]
        env.update({k: v.format(**fill) for k, v in step["env"].items()})
        kind, script = step["kind"], step["script"]
        if kind == "unit":
            env["QT_QPA_PLATFORM"] = "offscreen"
            return [os.path.join(BUILD_ROOT, "app", "tests", "unit", script), *args], jobdir
        if kind == "sh":
            if "ges_matrix" in script or script.endswith("run_ges.sh"):
                out = env["GCS_RENDER_EQUIV_OUT"]
                os.makedirs(out, exist_ok=True)
                shutil.copy(binary_of("ges"), out)
                shutil.copytree(os.path.join(self.media, "equiv"), os.path.join(out, "media"), dirs_exist_ok=True)
            path = os.path.join(ROOT, script)
            if script.endswith(".py"):
                return [sys.executable, path, *args], ROOT
            return [path, *args], ROOT
        if kind == "app":
            out = env["GCS_RENDER_EQUIV_OUT"]
            shutil.copytree(os.path.join(self.media, "equiv"), os.path.join(out, "media"), dirs_exist_ok=True)
            env["GCS_TEST_NO_ATSPI"] = "1"
            env["RE_TEST_SCRIPT"] = os.path.join(TESTS_DIR, "render_equiv", script)
            # run_app.sh's first argument only names the work folder, but the
            # render and wipe tests read it as their sub-command.
            # The colour tab test reads it as a part name.
            return [os.path.join(TESTS_DIR, "render_equiv", "run_app.sh"), *(args if script in (
                "test_app_render.py", "test_app_wipe.py", "test_app_colour_tab.py") else ["x", *args])], ROOT
        if kind == "api":
            env["GCS_TEST_NO_ATSPI"] = "1"
            golden = os.path.join(jobdir, "out", "golden")
            shutil.copytree(os.path.join(TESTS_DIR, "ui", "golden"), golden,
                            ignore=shutil.ignore_patterns("*.actual"), dirs_exist_ok=True)
            env["GCS_GOLDEN_DIR"] = golden
            return [os.path.join(TESTS_DIR, "ui", "run_ui_test.sh"), script, *args], ROOT
        if kind == "mcp":
            return [os.path.join(TESTS_DIR, "mcp", "run_mcp_test.sh"), script, *args], ROOT
        # AT-SPI: sandbox copy of tests/ui and a private D-Bus session, so the
        # test sees only its own app (and yours is not disturbed).
        sandbox = os.path.join(env["HOME"], "gcs")
        tests = fixtures.make_ui_sandbox(ROOT, self.media, sandbox)
        if script == "test_transition_unlink_drag.py":
            env["GCS_TEST_CONFIG_SEED"] = os.path.join(jobdir, "seed")
            fixtures.make_recent_project(tests, env["GCS_TEST_CONFIG_SEED"])
        real_runtime = os.environ.get("XDG_RUNTIME_DIR") or f"/run/user/{os.getuid()}"
        env.setdefault("PULSE_SERVER", f"unix:{real_runtime}/pulse/native")
        runtime = os.path.join(jobdir, "rt")
        os.makedirs(runtime, mode=0o700, exist_ok=True)
        env["XDG_RUNTIME_DIR"] = runtime
        env.pop("DBUS_SESSION_BUS_ADDRESS", None)
        env.pop("AT_SPI_BUS_ADDRESS", None)
        env["GCS_TEST_PRIVATE_BUS"] = "1"
        env["GCS_TEST_SCREEN"] = "1920x1080"  # the drag targets must be on screen
        # D-Bus starts the accessibility services with this environment.
        env["DISPLAY"] = env["GCS_TEST_DISPLAY"]
        return ["dbus-run-session", "--config-file=" + private_bus_config(jobdir), "--", os.path.join(tests, "ui", "run_ui_test.sh"), script, *args], sandbox

    def execute(self, job, index, total):
        with self.lock:
            self.counter += 1
            jobdir = os.path.join(self.work, str(self.counter))
        log_path = os.path.join(self.results, job.file + ".log")
        head = f"[{index:>{len(str(total))}}/{total}]"
        reason = self.machine.reason(job)
        broken = [t for t in targets_of(job) if t in self.broken]
        if reason:
            job.status, job.failure = "SKIP", reason
            self.write_log(job, log_path, "", [reason])
        elif broken:
            job.status, job.failure = "FAIL", f"build of '{broken[0]}' failed, see {self.broken[broken[0]]}"
            self.write_log(job, log_path, "", [job.failure])
        else:
            say(f"{head} start {job.name}")
            start = time.monotonic()
            try:
                self.run_steps(job, jobdir, log_path)
            except Exception as e:  # a runner problem must not stop the other tests
                job.status, job.failure = "FAIL", f"runner error: {e!r}"
                self.write_log(job, log_path, "", [job.failure])
            job.seconds = time.monotonic() - start
            self.collect(job, jobdir)
            shutil.rmtree(jobdir, ignore_errors=True)
        note = f"  {job.failure}" if job.status != "PASS" and job.failure else ""
        say(f"{head} {colour(f'{job.status:7}', COLOURS[job.status])} {job.name}  "
            f"{duration(job.seconds)}{note}"[:400])

    def run_steps(self, job, jobdir, log_path):
        tag = f"{os.getpid()}-{os.path.basename(jobdir)}"
        raw = os.path.join(jobdir, "output.log")
        os.makedirs(jobdir, exist_ok=True)
        deadline = time.monotonic() + job.test["timeout"]
        steps = steps_of(job.test, job.mode)
        if job.part:
            steps = steps[:1]
        code, why = 0, "ok"
        with open(raw, "a", buffering=1) as log, Display() as display:
            base = self.environment(job, jobdir, tag)
            follow = Follow(raw, job.name) if self.verbose else None
            if self.watch:
                base.update({"GCS_TEST_HOST_DISPLAY": os.environ["DISPLAY"],
                             "GCS_TEST_HOST_XAUTHORITY": os.environ.get("XAUTHORITY")
                             or os.path.expanduser("~/.Xauthority"),
                             "GCS_TEST_WINDOW_TITLE": f"TEST {job.name} - do not click"})
                if not any(s["kind"] in ("app", "api", "atspi", "mcp") for s in steps):
                    say(f"    (no window: {job.name} does not start the app)")
            for step in steps:
                env = dict(base)
                env["GCS_TEST_DISPLAY"] = env["GCS_CANARY_DISPLAY"] = display
                cmd, cwd = self.command(job, step, env, jobdir)
                log.write(f"##### {step['script']} {' '.join(cmd[1:])}\n")
                log.flush()
                step_code, why = run_process(cmd, log, env, cwd, max(1, deadline - time.monotonic()), tag, follow)
                code = code or step_code
                if why != "ok":
                    break
        with open(raw, errors="replace") as f:
            output = f.read()
        passed, total, failed = parse_checks(output)
        if total:
            job.checks = f"{passed}/{total}"
        errors = []
        if why == "stopped":
            job.status, job.failure = "STOPPED", "interrupted"
        elif why == "timeout":
            job.status, job.failure = "TIMEOUT", f"longer than {job.test['timeout']} s"
            errors = [job.failure, *failed[:20]]
        elif code == 0:
            job.status = "PASS"
        elif code == 3 and re.search(r"^SKIP: ", output, re.M):
            job.status, job.failure = "SKIP", re.findall(r"^SKIP: (.*)$", output, re.M)[-1]
        else:
            job.status = "FAIL"
            job.failure = first_failure(output, failed, code)
            errors = [*failed[:30], *error_tail(output), f"exit code {code}"]
        self.write_log(job, log_path, output, errors)

    def write_log(self, job, path, output, errors):
        with open(path, "w") as f:
            f.write(f"test:     {job.name}  ({job.test['title']})\n")
            f.write(f"mode:     {job.mode_label}\nresult:   {job.status}\n")
            if job.checks:
                f.write(f"checks:   {job.checks} passed\n")
            if errors:
                title = "why skipped" if job.status == "SKIP" else "ERROR SUMMARY"
                f.write(f"\n===== {title} =====\n" + "\n".join(errors) + "\n")
            if output:
                f.write("\n===== full output =====\n" + output)

    def collect(self, job, jobdir):
        """App logs and screenshots of this test, next to its log."""
        dest = os.path.join(self.results, job.file)
        for top, dirs, files in os.walk(jobdir):
            dirs[:] = [d for d in dirs if d not in ("media", "home", "tap", "rt", "grabs", ".cache", "golden")]
            for name in files:
                keep = name.endswith((".png", ".actual")) or (name.endswith(".log") and name != "output.log")
                if job.status == "PASS" and name in ("ui_test_openbox.log", "ui_test_xserver.log"):
                    keep = False
                src = os.path.join(top, name)
                if keep and os.path.isfile(src) and 0 < os.path.getsize(src) < 50_000_000:
                    self.copy_artifact(src, jobdir, dest)
        for src in glob.glob(os.path.join(jobdir, "out", "golden", "*.actual")):
            self.copy_artifact(src, jobdir, dest)

    def copy_artifact(self, src, jobdir, dest):
        rel = os.path.relpath(src, jobdir).replace(os.sep, "_")
        os.makedirs(dest, exist_ok=True)
        shutil.copyfile(src, os.path.join(dest, rel.removeprefix("out_")))


def private_bus_config(jobdir):
    """A session bus that can start the accessibility services and nothing
    else (no desktop portals, no file system mounts)."""
    services = os.path.join(jobdir, "dbus-services")
    os.makedirs(services, exist_ok=True)
    with open("/usr/share/dbus-1/services/org.a11y.Bus.service") as f:
        lines = [line for line in f if not line.startswith("SystemdService=")]
    with open(os.path.join(services, "org.a11y.Bus.service"), "w") as f:
        f.writelines(lines)
    path = os.path.join(jobdir, "dbus.conf")
    with open(path, "w") as f:
        f.write(f"""<busconfig>
 <type>session</type>
 <listen>unix:tmpdir=/tmp</listen>
 <servicedir>{services}</servicedir>
 <policy context="default">
  <allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/>
 </policy>
</busconfig>
""")
    return path


# -- reading test output -----------------------------------------------------

def parse_line(line):
    """(ok, description) when the line reports one check, else None."""
    if line.startswith("{"):  # app tests: only the top-level "ok" of a "check"
        try:
            d = json.loads(line)
        except ValueError:
            return None
        if isinstance(d, dict) and "check" in d and "ok" in d:
            return bool(d["ok"]), str(d["check"])
    elif re.match(r"\s+ok   ", line) or line.startswith("PASS   : ") or line.strip() == "matches golden":
        return True, re.sub(r"^(\s+ok   |PASS   : )", "", line).strip()
    elif re.match(r"\s+FAIL[ :]", line) or line.startswith("FAIL!  : "):
        return False, re.sub(r"^\s*(FAIL!  : |FAIL[ :]+)", "", line).strip()
    return None


class Follow:
    """Prints every check of a running test as soon as it is in the output."""

    def __init__(self, path, name):
        self.file, self.name, self.rest, self.case = open(path, errors="replace"), name, "", ""

    def __call__(self):
        lines = (self.rest + self.file.read()).split("\n")
        self.rest = lines.pop()
        for line in lines:
            if line.startswith("=== ") and line.endswith(" ==="):
                self.case = line.strip("= ")
            found = parse_line(line)
            if found:
                ok, what = found
                if what == "matches golden":
                    what = f"{self.case} matches golden"
                say(f"    {colour('ok  ', '32') if ok else colour('FAIL', '31')} {self.name}: {what[:200]}")


def parse_checks(output):
    """(passed, total, the failed checks) from the formats the tests use."""
    passed, failed = 0, []
    for line in output.splitlines():
        found = parse_line(line)
        if not found:
            continue
        if found[0]:
            passed += 1
        elif line.startswith("{"):
            failed.append(f"check failed: {found[1]}  {line[:600]}")
        else:
            failed.append(line.strip())
    failed = list(dict.fromkeys(failed))  # some scripts repeat their failures at the end
    totals = re.findall(r"^=== (\d+) passed, (\d+) failed ===", output, re.M)
    if totals:
        passed = sum(int(t[0]) for t in totals)
        return passed, passed + sum(int(t[1]) for t in totals), failed
    total = passed + len(failed)
    bars = re.findall(r"^BAR .*: (\d+) over the bar of (\d+)", output, re.M)
    if bars and not total:
        over, total = (sum(int(b[i]) for b in bars) for i in (0, 1))
        passed = total - over
        failed = [f"{over} comparisons over the bar"] if over else []
    return passed, total, failed


def first_failure(output, failed, code):
    if failed:
        text = failed[0].removeprefix("check failed: ")
        return text.split('  {"check"')[0]
    for pattern in (r"^(?:FAIL|RESULT:? FAIL)[: ]+(?!\(exit)(.+)$",
                    r"^((?:[A-Za-z_.]+(?:Error|Exception|Exit)): .+)$", r"^(.*(?:error:|CRITICAL).*)$"):
        found = re.findall(pattern, output, re.M)
        if found:
            return found[0].strip()
    return f"exit code {code}"


def error_tail(output):
    lines = output.splitlines()
    for i in range(len(lines) - 1, -1, -1):
        if lines[i].startswith("Traceback "):
            return lines[i:i + 30]
    return ["--- last lines ---", *lines[-25:]]


# -- report ------------------------------------------------------------------

def table(jobs, width, paint):
    name_w = max([len(j.name) for j in jobs] + [4])
    group_w = max([len(j.test["group"]) for j in jobs] + [5])
    header = f"{'TEST':{name_w}}  {'GROUP':{group_w}}  {'MODE':4}  {'RESULT':7}  {'TIME':>7}  {'CHECKS':>9}  FIRST FAILURE / REASON"
    rows = [header, "-" * len(header)]
    for j in jobs:
        left = f"{j.name:{name_w}}  {j.test['group']:{group_w}}  {j.mode_label:4}  "
        status = f"{j.status:7}"
        right = f"  {duration(j.seconds):>7}  {j.checks:>9}  "
        note = j.failure if j.status != "PASS" else ""
        room = max(30, width - len(left) - len(status) - len(right))
        if len(note) > room:
            note = note[:room - 3] + "..."
        rows.append(left + (colour(status, COLOURS[j.status]) if paint else status) + right + note)
    return "\n".join(rows)


def report(jobs, results, wall, args_text):
    count = {s: sum(j.status == s for j in jobs) for s in COLOURS}
    totals = ", ".join(f"{n} {s}" for s, n in count.items() if n) or "nothing ran"
    foot = f"\nTotal: {len(jobs)} tests: {totals}\nWall time: {duration(wall)}\nResults: {results}"
    tty = sys.stdout.isatty()
    say("\n" + table(jobs, shutil.get_terminal_size().columns if tty else 170, tty))
    say(foot)
    with open(os.path.join(results, "summary.txt"), "w") as f:
        f.write(f"tests/run_tests.sh {args_text}\n\n" + table(jobs, 250, False) + "\n" + foot + "\n")
    with open(os.path.join(results, "summary.json"), "w") as f:
        json.dump({"arguments": args_text, "wallSeconds": round(wall, 1), "totals": count,
                   "tests": [{"name": j.name, "id": j.test["id"], "title": j.test["title"],
                              "group": j.test["group"], "mode": j.mode_label, "result": j.status,
                              "seconds": None if j.seconds is None else round(j.seconds, 1),
                              "checks": j.checks, "failure": j.failure if j.status != "PASS" else "",
                              "log": j.file + ".log"} for j in jobs]}, f, indent=1)


# -- main --------------------------------------------------------------------

EXAMPLES = """\
examples:
  tests/run_tests.sh                         the main tests
  tests/run_tests.sh --list                  all groups and tests
  tests/run_tests.sh colour                  one group
  tests/run_tests.sh esc-windows             one test
  tests/run_tests.sh colour-nodes:cpu        one test, CPU timeline only
  tests/run_tests.sh grade-graph-match/compat    one sub-test
  tests/run_tests.sh unit proxy -j 2         several at once
  tests/run_tests.sh --watch esc-windows     see the app while it is tested
"""


def arguments(argv):
    p = argparse.ArgumentParser(
        prog="tests/run_tests.sh", epilog=EXAMPLES, formatter_class=argparse.RawDescriptionHelpFormatter,
        description="Runs the tests of GPU Cine Studio on virtual displays with sound switched off, and "
                    "shows a table. Output of every test: test_results/<date_time>/.")
    p.add_argument("names", nargs="*", metavar="name", help="group, test, test:gl, test:cpu or test/sub-test")
    p.add_argument("--list", action="store_true", help="show all groups and tests and exit")
    p.add_argument("--all", action="store_true", help="also the tests that only run when named")
    p.add_argument("--mode", choices=("gl", "cpu", "both"), default="both",
                   help="for tests that run in both: GL timeline, CPU timeline or both (default)")
    p.add_argument("-j", "--jobs", type=int, default=3, help="tests running at the same time (default 3)")
    p.add_argument("--watch", "--show", action="store_true",
                   help="watch the tests: the app is shown in a window on your desktop (Xephyr), one test "
                        "at a time, checks printed as they happen. Keep your mouse away from that window")
    p.add_argument("-v", "--verbose", action="store_true", help="print every check as it happens")
    p.add_argument("--repeat", type=int, default=1, metavar="N", help="run the selection N times")
    p.add_argument("--no-build", action="store_true", help="use what is already built in build-tests/")
    p.add_argument("--virtual", action="store_true", help=argparse.SUPPRESS)  # old spelling: always so now
    return p.parse_args(argv)


def watch_problem():
    if not os.environ.get("DISPLAY"):
        return "no DISPLAY is set - start it from a terminal on your desktop"
    if not shutil.which("Xephyr"):
        return "Xephyr is missing: sudo apt install xserver-xephyr"
    r = subprocess.run(["xdotool", "getdisplaygeometry"], capture_output=True) if shutil.which("xdotool") else None
    if r is not None and r.returncode:
        return f"cannot open the display {os.environ['DISPLAY']}"
    return None


def main(argv):
    if "--real" in argv:
        say("--real is gone: the runner only uses virtual displays. To watch one UI test on your own\n"
            "screen use tests/ui/run_ui_test.sh --real <script>.")
        return 2
    args = arguments(argv)
    if args.list:
        list_tests()
        return 0
    try:
        jobs = select(args.names, args.mode, args.all)
    except UsageError as e:
        print(e, file=sys.stderr)
        return 2
    if not jobs:
        print("Nothing to run with this selection.", file=sys.stderr)
        return 2
    if args.watch:
        problem = watch_problem()
        if problem:
            print(f"--watch cannot run: {problem}", file=sys.stderr)
            return 2
        args.jobs = 1
    if args.repeat > 1:
        jobs = [Job(j.test, j.mode, j.part, n) for n in range(1, args.repeat + 1) for j in jobs]

    def stop(signum, frame):
        if not stopping.is_set():
            stopping.set()
            os.write(2, b"\nStopping: ending the running tests, then the table...\n")

    for s in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(s, stop)

    os.umask(0o022)
    os.makedirs(RESULTS_ROOT, exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y-%m-%d_%H-%M-%S")
    results, n = os.path.join(RESULTS_ROOT, stamp), 1
    while os.path.exists(results):
        n += 1
        results = os.path.join(RESULTS_ROOT, f"{stamp}_{n}")
    os.makedirs(results)
    work = tempfile.mkdtemp(prefix="gcsr.", dir="/tmp")  # short: Unix socket paths live below it
    machine = Machine()
    run = Run(machine, results, work, args.watch, args.verbose)
    started = time.monotonic()
    say(f"{len(jobs)} test(s). Results: {results}")
    if args.watch:
        say(colour("Watching: do not move the mouse over that window or click in it, checks could fail.", "33"))
    try:
        prepare(run, jobs, args.no_build)
        schedule(run, jobs, max(1, args.jobs))
    finally:
        for j in jobs:
            if j.status == "NOT RUN" and stopping.is_set():
                j.failure = "interrupted before it started"
        report(jobs, results, time.monotonic() - started, " ".join(argv))
        shutil.rmtree(work, ignore_errors=True)
    if stopping.is_set():
        return 130
    return 0 if all(j.status in ("PASS", "SKIP") for j in jobs) else 1


def prepare(run, jobs, no_build):
    """Prerequisites, build and test media."""
    machine = run.machine
    reasons = {}
    for j in jobs:
        why = machine.reason(j)
        if why:
            reasons.setdefault(why, []).append(j.name)
    for why, names in reasons.items():
        say(colour("SKIP", "33") + f" {len(names)} test(s): {why}")
    runnable = [j for j in jobs if not machine.reason(j)]
    if not runnable:
        return
    os.makedirs(BUILD_ROOT, exist_ok=True)
    targets = set().union(*(targets_of(j) for j in runnable))
    needs_media = any(s["kind"] != "unit" for j in runnable for s in steps_of(j.test, j.mode))
    with open(os.path.join(BUILD_ROOT, ".lock"), "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        for target in ("app", "equiv", "wipe", "ges"):
            if target not in targets or stopping.is_set():
                continue
            log_path = os.path.join(run.results, f"build-{target}.log")
            if no_build:
                if not os.path.exists(binary_of(target)):
                    run.broken[target] = "(not built yet: run once without --no-build)"
                continue
            say(f"Building '{target}' in build-tests/ (log: {os.path.basename(log_path)}) ...")
            start = time.monotonic()
            with open(log_path, "w") as log:
                ok = build(target, machine, log, f"{os.getpid()}-build")
            say(f"  {'built' if ok else colour('BUILD FAILED', '31')} in {duration(time.monotonic() - start)}")
            if not ok:
                run.broken[target] = log_path
        if "app" in targets and "app" not in run.broken and not stopping.is_set():
            # A snapshot: rebuilding while the tests run cannot change them.
            os.makedirs(os.path.join(run.work, "bin"))
            shutil.copy(binary_of("app"), os.path.join(run.work, "bin"))
        if needs_media and machine.check("ffmpeg") is None and not stopping.is_set():
            say("Preparing test media (slow the first time only) ...")
            code, why = run_process(
                [sys.executable, "-B", "-c", "import sys; sys.path.insert(0, sys.argv[1]); import fixtures; "
                 "fixtures.make_media(sys.argv[2], sys.argv[3])", HERE, ROOT, run.media],
                sys.stdout, build_env(machine), ROOT, 1800, f"{os.getpid()}-media")
            if why == "ok" and code != 0:
                raise SystemExit("Could not generate the test media (see the message above).")


def schedule(run, jobs, parallel):
    """Independent tests `parallel` at a time, then the 'alone' ones one by one."""
    total = len(jobs)
    numbered = list(enumerate(jobs, 1))
    shared = [(i, j) for i, j in numbered if not j.test["alone"]]
    alone = [(i, j) for i, j in numbered if j.test["alone"]]
    lock = threading.Lock()

    def worker(queue):
        while not stopping.is_set():
            with lock:
                if not queue:
                    return
                index, job = queue.pop(0)
            run.execute(job, index, total)

    for queue, width in ((shared, parallel), (alone, 1)):
        threads = [threading.Thread(target=worker, args=(queue,)) for _ in range(width)]
        for t in threads:
            t.start()
        for t in threads:
            while t.is_alive():
                t.join(0.2)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
