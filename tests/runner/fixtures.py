"""Generated, silent test media and projects for tests/run_tests.sh.

Nothing here comes from the user's files: everything is made by ffmpeg's
lavfi sources. Media are generated once into <build-tests>/media.
"""
import json
import os
import shutil
import subprocess
import sys

T709 = ["-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", "-color_range", "tv"]


def _ffmpeg(out, args):
    """Write out atomically, only if it does not exist yet."""
    if os.path.exists(out):
        return
    root, ext = os.path.splitext(out)
    tmp = root + ".part" + ext
    subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", *args, tmp], check=True)
    os.replace(tmp, out)


def _video(out, source, size, seconds, extra=(), tags=True, audio=False, codec="libx264"):
    args = ["-f", "lavfi", "-i", f"{source}=size={size}:rate=25:duration={seconds}"]
    if audio:  # silent stereo track
        args += ["-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", str(seconds), "-c:a", "aac"]
    args += ["-c:v", codec, "-preset", "veryfast", "-g", "25", "-bf", "0", "-pix_fmt", "yuv420p"]
    if codec == "libx265":
        args += ["-x265-params", "log-level=error"]
    _ffmpeg(out, args + (T709 if tags else []) + list(extra))


def make_media(root, media_dir):
    """Returns the media directory with fx/, equiv/, pp/ and ui/ filled."""
    fx, pp, ui, equiv = (os.path.join(media_dir, d) for d in ("fx", "pp", "ui", "equiv"))
    for d in (fx, pp, ui):
        os.makedirs(d, exist_ok=True)
    # RE_FX_MEDIA of the effect tests
    _video(os.path.join(fx, "dji.mp4"), "testsrc2", "1280x720", 6)
    _video(os.path.join(fx, "autel.mp4"), "testsrc", "1280x720", 6)
    _video(os.path.join(fx, "sd_untagged.mp4"), "testsrc2", "720x576", 6, tags=False)
    _video(os.path.join(fx, "a.mp4"), "testsrc2", "1920x1080", 10)
    _video(os.path.join(fx, "b.mp4"), "testsrc", "1920x1080", 10)
    _ffmpeg(os.path.join(fx, "still.png"), ["-f", "lavfi", "-i", "testsrc=size=1280x720:rate=25",
                                            "-frames:v", "1"])
    _ffmpeg(os.path.join(fx, "sil.wav"), ["-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "10",
                                          "-c:a", "pcm_s16le"])
    # tests/render_equiv media (same script the tests use)
    subprocess.run([os.path.join(root, "tests/render_equiv/mkmedia.sh"), equiv],
                   check=True, stdout=subprocess.DEVNULL)
    # long clips for the proxy tests (PP_MEDIA; same content the test would make)
    long1 = os.path.join(pp, "long1.mp4")
    _ffmpeg(long1, ["-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=25:duration=400", "-c:v", "libx264",
                    "-preset", "ultrafast", "-crf", "28", "-g", "25", "-bf", "0", "-pix_fmt", "yuv420p", "-an"])
    for name in ("long2.mp4", "long3.mp4"):
        if not os.path.exists(os.path.join(pp, name)):
            shutil.copyfile(long1, os.path.join(pp, name))
    # sample files of the UI (AT-SPI) tests
    _video(os.path.join(ui, "test1_full_hd_h264.mp4"), "testsrc2", "1920x1080", 10, audio=True)
    _video(os.path.join(ui, "test1_full_hd_h265.mp4"), "smptebars", "1920x1080", 10, audio=True,
           codec="libx265")
    return media_dir


def make_ui_sandbox(root, media_dir, sandbox):
    """A private copy of tests/ui with its own sourceFiles / testProjects, so
    the AT-SPI tests never read or write anything outside the sandbox."""
    tests = os.path.join(sandbox, "tests")
    shutil.copytree(os.path.join(root, "tests", "ui"), os.path.join(tests, "ui"),
                    ignore=shutil.ignore_patterns("__pycache__", "*.actual", "recordings", "inspect.py"))
    shutil.copy(os.path.join(root, "tests", "common_project.py"), tests)
    shutil.copytree(os.path.join(media_dir, "ui"), os.path.join(tests, "sourceFiles"))
    os.makedirs(os.path.join(tests, "testProjects"))
    return tests


def make_recent_project(tests_dir, seed_dir):
    """Project "test1" (two adjacent linked A/V clips) as the only recent
    project, for test_transition_unlink_drag.py."""
    sys.path.insert(0, tests_dir)
    import common_project
    sys.path.remove(tests_dir)
    d = os.path.join(tests_dir, "testProjects", "test1")
    os.makedirs(d)
    media = os.path.join(tests_dir, "sourceFiles", "test1_full_hd_h264.mp4")
    name = os.path.basename(media)

    def clip(cid, track, start, offset, other):
        audio = track.startswith("A")
        return {"clipId": cid, "trackId": track, "itemName": name, "itemPath": "file://" + media,
                "startTime": start, "durationSeconds": 4.0, "sourceOffset": offset,
                "hasVideo": not audio, "hasAudio": audio, "hasTransition": False, "transitionDuration": 0,
                "transitionType": "", "transitionCutOffset": 0, "transitionOriginalBId": "",
                "transitionOriginalStartB": 0, "transitionAudioTrimA": 0, "linkGroupId": "g" + cid[1:],
                "linkedClipId": other, "isLinked": True, "sourceItemId": "item_1", "waveformPath": "",
                "effects": "", "clipKind": "", "titleParams": ""}

    def track(tid, kind):
        return {"trackId": tid, "trackType": kind, "muted": False, "solo": False, "locked": False,
                "visible": True, "volume": 1.0}

    project = {
        "version": "1.0",
        "projectSettings": {"fileName": "test1.gpucs", "location": d, "name": "test1", "description": "",
                            "profile": {"width": 1920, "height": 1080, "fps": "25.00"},
                            "videoTracks": 2, "audioTracks": 2,
                            "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                            "currentWorkspace": "Editing"},
        "projectBin": {"sourceFiles": [{"audioChannels": 2, "duration": "00:00:10.00", "id": "item_1",
                                        "metadata": {"duration": "00:00:10.00", "hasAudioStream": True,
                                                     "frameRate": "25.00 fps", "resolution": "1920x1080",
                                                     "videoCodec": "H.264"},
                                        "name": name, "path": "file://" + media, "type": "video"}]},
        "editing": {"clips": [clip("v1", "V1", 0.0, 1.0, "a1"), clip("v2", "V1", 4.0, 3.0, "a2"),
                              clip("a1", "A1", 0.0, 1.0, "v1"), clip("a2", "A1", 4.0, 3.0, "v2")],
                    "tracks": [track("V2", "video"), track("V1", "video"),
                               track("A1", "audio"), track("A2", "audio")],
                    "pixelsPerSecond": 50},
    }
    path = os.path.join(d, "test1.gpucs")
    with open(path, "w") as f:
        json.dump(common_project.to_timelines(project), f, indent=1)
    os.makedirs(seed_dir, exist_ok=True)
    with open(os.path.join(seed_dir, "config.json"), "w") as f:
        json.dump({"recentProjects": [{"path": path, "name": "test1",
                                       "lastOpened": "2000-01-01T00:00:00"}]}, f)
