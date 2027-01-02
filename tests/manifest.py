"""The list of all tests known to tests/run_tests.sh. Adding a test = adding
one T(...) entry below; the runner needs nothing else.

T(id, group, title, description, steps, ...)
  id        short name typed on the command line (also the log file name)
  group     subject; `run_tests.sh <group>` runs all of them
  title     descriptive name, shown by --list and in the log header
  steps     what to run, one or more of:
              app(script, *args, env={})    tests/render_equiv script in the app (run_app.sh)
              api(script, *args)            tests/ui script that only uses the test API
              atspi(script, *args)          tests/ui script that drives the UI through AT-SPI
              mcp(script, *args)            tests/mcp script (run_mcp_test.sh)
              unit(program)                 tests/unit QtTest program
              sh(program, *args, env={})    any other command (path from the repo root)
            A dict {"gl": [...], "cpu": [...]} gives different steps per mode.
  modes     ("gl", "cpu"): run twice, with GCS_GL_TIMELINE=1 and =0.
            "gl" (default) or "none" (no app timeline involved): run once.
  timeout   seconds per run
  alone     True: timing sensitive (or needs the machine to itself), never
            runs next to another test
  default   False: only when asked for by name (or --all)
  parts     {sub-test: arguments that replace the step's arguments}
            "functions": the sub-test is passed on as a QtTest function name
  needs     extra prerequisites: gpu, hw-egl, numpy (see runner.py)
  build     extra things to build: equiv, wipe, ges (the app is implied)

In arguments and env values: {root} repo, {media} generated test media,
{work} this run's work folder, {hwegl} gpu-nvidia or gpu-mesa.
"""
import glob
import os

HERE = os.path.dirname(os.path.abspath(__file__))


def _step(kind, script, args, env=None):
    return {"kind": kind, "script": script, "args": list(args), "env": dict(env or {})}


def app(script, *args, env=None):
    return _step("app", script, args, env)


def api(script, *args, env=None):
    return _step("api", script, args, env)


def atspi(script, *args, env=None):
    return _step("atspi", script, args, env)


def mcp(script, *args, env=None):
    return _step("mcp", script, args, env)


def unit(program):
    return _step("unit", program, [])


def sh(program, *args, env=None):
    return _step("sh", program, args, env)


TESTS = []
SETS = {}  # one name for several tests


def T(id, group, title, description, steps, modes="gl", timeout=900, alone=False,
      default=True, parts=None, needs=(), build=()):
    TESTS.append(dict(id=id, group=group, title=title, description=description,
                      steps=steps, modes=(modes,) if isinstance(modes, str) else tuple(modes),
                      timeout=timeout, alone=alone, default=default, parts=parts or {},
                      needs=tuple(needs), build=tuple(build)))


# Other spellings accepted for a group name.
ALIASES = {"proxy": "proxy-cache", "cache": "proxy-cache", "color": "colour",
           "mcp": "ai-mcp", "ai": "ai-mcp", "render": "render-export",
           "export": "render-export", "gpu": "gpu-cpu-match"}

BOTH = ("gl", "cpu")
BACKENDS = ("gpu-gles", "gpu-nvidia", "gpu-mesa", "llvmpipe")

# -- unit --------------------------------------------------------------------
for _id, _prog, _title, _desc in (
        ("unit-mcp-common", "tst_mcpcommon", "Shared MCP message helpers", "MCP server / relay common code"),
        ("unit-mcp-session", "tst_mcpsession", "MCP session protocol", "initialize, tool listing, errors"),
        ("unit-schema-check", "tst_schemacheck", "Tool argument schema checker", "JSON schemas of the AI tools"),
        ("unit-time-format", "tst_timefmt", "Time and timecode formatting", "seconds / frames / timecode"),
        ("unit-timeline-compact", "tst_timelinecompact", "Compact timeline JSON", "what get_timeline returns"),
        ("unit-undo-stack", "tst_undostack", "Undo / redo stack", "UndoStack steps and labels"),
        ("unit-push-planner", "tst_pushplanner", "Push planner", "PushPlanner.js: table and random timelines"),
        ("unit-nested-timelines", "tst_nestedtimelines", "Timelines inside timelines: rules", "NestedTimelines.js: circles, size and rate, where used, clips for the engine"),
        ("unit-otio", "tst_otio", "OpenTimelineIO export and import", "our timelines there and back, other programs' files, broken files"),
        ("unit-fcpxml", "tst_fcpxml", "Final Cut Pro XML export and import", "our timelines there and back, other programs' files, broken files"),
        ("unit-timeline-file", "tst_timelinefile", "Own timeline file and import from projects", "there and back, new ids, bin folders, moved files, damaged and newer files"),
        ("unit-report-files", "tst_reportfiles", "Problem report: private data and the .zip", "names, keys, passwords, addresses taken out; what stays; the zip read by another program"),
        ("unit-gpu-free-memory", "tst_gpufreememory", "Free GPU memory in the header", "AMD, integrated Intel, not known"),
        ("unit-ai-models", "tst_aimodels", "AI models: list, worker messages, archives", "broken lists, messages and archives are refused"),
        ("unit-camera-list", "tst_cameralist", "Cameras and lenses", "the file of the program, the user's own, broken files"),
        ("unit-speech-lines", "tst_speechlines", "Transcripts: lines and subtitle files", "sentences, pauses, long lines, .srt and .vtt"),
        ("unit-track-maths", "tst_trackmath", "Window tracker: the measuring", "moves, zooms and turns with known answers, partly covered, nothing to follow"),
        ("unit-stab-maths", "tst_stabmath", "Stabilising: the arithmetic", "the way of a made-up camera found again with its read-out and lens, made calm, drawn"),
        ("unit-audio-analysis", "tst_audioanalysis", "Sound measurements", "loudness, true peak, clipping, silences, tempo and beats of signals with known answers"),
        ("unit-auto-lut-math", "tst_autolutmath", "Automatic colour: pictures and LUTs", "the model's own numbers, LUT put together and fitted, .cube files"),
        ("unit-mask-math", "tst_maskmath", "Object mask: the arithmetic", "pictures for the model, masks back, the cut around the object, which answer is taken, grow and soften"),
        ("unit-object-links", "tst_objectlinks", "Objects in nodes and titles", "layers filled in, a title follows over cuts, gaps, speed, tracks and sizes; smoothing, few keyframes"),
        ("unit-half-precision", "tst_halfprecision", "AI models with 16-bit numbers", "what gets 16 bits and what stays, inputs and outputs, broken files, stopping; large steps in parts"),
        ("unit-frame-encode", "tst_frameencode", "Preview frame encoding", "scaling and encoding of preview_frame images")):
    T(_id, "unit", _title, _desc, [unit(_prog)], modes="none", timeout=120, parts="functions")

# -- edit --------------------------------------------------------------------
_CASES = sorted(os.path.basename(p)[:-5] for p in glob.glob(os.path.join(HERE, "ui", "golden", "*.json")))
T("edit-operations", "edit", "Edit operations give the recorded timeline",
  "split, delete, trim, transitions, effects, tracks against golden files (UI and AI tool path)",
  [api("test_edit_golden.py", "--path", "both")],
  parts={c: ["--path", "both", "--case", c] for c in _CASES})
T("add-clip-drag", "edit", "New project, drag a clip onto the timeline",
  "drives the real UI: New Project, Media Browser, drag to V1, save",
  [atspi("test_add_video_to_timeline.py")], alone=True)
T("add-two-clips", "edit", "Two clips dragged back to back",
  "drives the real UI: two files into the bin and onto V1 without overlap",
  [atspi("test_add_two_clips.py")], alone=True)
T("add-two-clips-api", "edit", "Two clips back to back (quick set-up)",
  "project set up through the test API, the two drags done in the UI",
  [atspi("test_add_two_clips_api.py")], alone=True)
T("delete-linked-tracks", "edit", "Deleting a track takes its linked tracks",
  "warning dialog names the linked tracks; one undo step",
  [atspi("test_delete_linked_tracks_api.py")], alone=True)
T("unlink-transition-drag", "edit", "Dragging an unlinked transition clip does not freeze",
  "add transition, unlink audio/video, drag rapidly",
  [atspi("test_transition_unlink_drag.py")], alone=True)

# -- timeline ------------------------------------------------------------------
T("timelines", "timeline", "Several timelines in one project",
  "switch, duplicate, rename, delete, save and load", [app("test_app_timelines.py")], modes=BOTH)
T("otio", "timeline", "OpenTimelineIO export and import",
  "there and back the same, several timelines, missing media, other programs", [app("test_app_otio.py")], modes=BOTH)
T("timeline-file", "timeline", "Own timeline file and import from another project",
  "a whole project into a second one: the same timelines, bin folders, embedded and missing files, damaged files",
  [app("test_app_timeline_file.py")], modes=BOTH)
T("fcpxml", "timeline", "Final Cut Pro XML export and import",
  "the cut there and back, sound, timelines inside timelines, broken files", [app("test_app_fcpxml.py")], modes=BOTH)
T("timeline-pan", "timeline", "Grab and drag scrolling of the timeline",
  "real mouse drags, throw scroll, clip drag, playback", [app("test_app_timeline_pan.py")], alone=True)
T("filmstrip", "timeline", "Thumbnails on timeline clips",
  "filmstrip appears, length text, fast zoom, on/off switch",
  [app("test_app_timeline_filmstrip.py")], modes=BOTH)

# -- colour ------------------------------------------------------------------
# test_app_colour_tab.py is split into parts (its first argument); each part is
# its own entry, so they run side by side. "colour-tab" selects all of them.
COLOUR_PARTS = (
    ("colour-scopes", "scopes", "Colour tab: scopes", "waveform, parade, vectorscope, histogram"),
    ("colour-thumbnail-strip", "strip", "Colour tab: mini timeline and thumbnail strip",
     "layout, clip selection, thumbnails"),
    ("colour-nodes", "nodes", "Colour tab: node editor", "add, connect, delete, enable nodes"),
    ("colour-node-graph", "graph", "Colour tab: node graph layouts", "serial and parallel graphs, mixer"),
    ("colour-resolve-layout", "resolve", "Colour tab: panel layout like Resolve", "palette and header layout"),
    ("colour-controls", "controls", "Colour tab: wheels, sliders, curves, LUT", "the colour controls"),
    ("colour-primaries", "primaries", "Colour tab: Primaries", "wheels, bars, log wheels, pickers, auto balance, reset all"),
    ("colour-qualifier", "qualifier", "Colour tab: qualifier", "pickers and key output"),
    ("colour-leave", "leave", "Colour tab: leaving and coming back", "state after switching workspace"))
for _id, _part, _title, _desc in COLOUR_PARTS:
    T(_id, "colour", _title, _desc, [app("test_app_colour_tab.py", _part)], modes=BOTH)
SETS["colour-tab"] = [p[0] for p in COLOUR_PARTS]
T("grade", "colour", "Colour grade is applied, kept and exported",
  "node graph built from a clip's grade; other edits keep it", [app("test_app_grade.py")], modes=BOTH)

# -- effects -----------------------------------------------------------------
T("effects-noflash", "effects", "Editing effects never flashes a black frame",
  "every frame handed to the monitor is checked during effect edits",
  [app("test_app_effects_noflash.py")], modes=BOTH, alone=True, needs=("numpy",))
T("effects-panel", "effects", "The Effects panel: categories, cards, search, favourites, adding",
  "three widths, wheel and touchpad, stars, +, drag onto a clip, greyed out",
  [app("test_app_effects_panel.py", env={"GCS_TEST_SCREEN": "1600x1200"})], modes=BOTH)
T("gpu-effects", "effects", "Colour balance and gamma run on the right path",
  "GPU chain, wrapped CPU chain and CPU timeline; live edits and keyframes",
  {"gl": [app("test_app_gpufx.py", "--expect", "gpu"),
          app("test_app_gpufx.py", "--expect", "wrapped",
              env={"GCS_GPU_EFFECTS": "-colorbalance,-gamma"})],
   "cpu": [app("test_app_gpufx.py", "--expect", "cpu")]}, modes=BOTH, needs=("numpy",))
T("image-overlay", "effects", "Image overlay: GPU, wrapped and CPU versions",
  "keyframes and live edits; GPU and wrapped pictures must be identical",
  {"gl": [app("test_app_overlay.py", "--expect", "gpu", env={"GCS_RENDER_EQUIV_OUT": "{work}/ov-gpu"}),
          app("test_app_overlay.py", "--expect", "wrapped",
              env={"GCS_RENDER_EQUIV_OUT": "{work}/ov-wrapped", "GCS_GPU_EFFECTS": "-imageoverlay"}),
          sh("tests/render_equiv/compare_overlay.py",
             "{work}/ov-gpu/app-x-gl1/grabs", "{work}/ov-wrapped/app-x-gl1/grabs")],
   "cpu": [app("test_app_overlay.py", "--expect", "cpu")]}, modes=BOTH, needs=("numpy",))
T("nested-match", "timeline", "A timeline inside another gives the same picture and sound",
  "preview and export: plain, trimmed, two levels deep, holes, muted track",
  [app("test_app_nested.py", env={"NESTED_PART": "match", "GCS_RENDER_TAP_FRAMES": ",".join(map(str, range(176)))})],
  default=False, modes=BOTH, needs=("numpy",))
T("nested-mix", "timeline", "Clips and timelines mixed on one track",
  "dissolve at every kind of join, wipe between timelines, the linked sound's crossfades",
  [app("test_app_nested.py", env={"NESTED_PART": "mix", "GCS_RENDER_TAP_FRAMES": ",".join(map(str, range(400)))})],
  default=False, modes=BOTH, alone=True, needs=("numpy",))
T("nested-join", "timeline", "Playing from a clip into a nested timeline",
  "cuts and dissolves inside it and at its start: the picture goes on past each of them",
  [app("test_app_nested_join.py")], default=False, modes=BOTH, alone=True, needs=("numpy",))
T("replace-and-seek", "timeline", "A jump right after the clip list was replaced",
  "a plain list with dissolves, replaced for a minute: no jump is refused or lost",
  [app("test_app_nested.py", env={"NESTED_PART": "replace"})], default=False, modes=BOTH, needs=("numpy",))
T("nested-rules", "timeline", "A timeline as a clip: saved, split, undone; not deleted while used",
  "loads and shows the inner picture, circles and other sizes refused, connected timelines change size together",
  [app("test_app_nested_rules.py")], modes=BOTH, needs=("numpy",))
T("linked-timelines", "timeline", "A timeline of another project as a clip",
  "linked, saved, the other project changed (load now / later / at the next opening), moved away and located, read-only, refusals",
  [app("test_app_linked.py")], modes=BOTH, needs=("numpy",))
T("linked-proxies", "timeline", "Linked timelines play from their project's proxies",
  "the set is offered, nearest size, only read, not of another version of the file; the render takes the originals; the monitor's bottom row when narrow",
  [app("test_app_linked_proxies.py")], modes=BOTH, needs=("numpy",))
T("gallery", "colour", "Colour tab: Gallery",
  "stills: take, compare split with the scopes, apply, rename, delete, save, save as; the five AI tools",
  [app("test_app_gallery.py")], modes=BOTH, needs=("numpy",))
T("auto-lut", "colour", "Colour tab: AutoLUT / DeepLPF and the LUTs page",
  "real ONNX Runtime, made-up models: the A button's modes, node before the selected one, drag onto a node, import, export, rename, delete, save as",
  [app("test_app_auto_lut.py")], modes=BOTH, needs=("numpy",))
for _p, _w in (("ui", "the palette bar, tracks, Auto-Keyframe, select, drag, menus"),
               ("panel", "switches, zoom, wide, a moving window, All / Color, stills, pasting"), ("render", "render = preview frame by frame, trim, split"),
               ("ai", "set / list / remove_keyframes on the grade, refusals")):
    T("grade-keyframes-" + _p, "colour", "Keyframes in a grade: " + _p, _w,
      [app("test_app_grade_keyframes.py", env={"GKF_PART": _p, "GCS_RENDER_TAP_FRAMES": ",".join(map(str, range(170, 250)))})], modes=BOTH, needs=("numpy",))
T("tracker", "colour", "Colour tab: window tracker",
  "both ways, one frame, in parts, moved after it, saved, nothing to follow, AI",
  [app("test_app_tracker.py")], modes=BOTH, needs=("numpy",))
T("object-mask", "colour", "Logging: clicks on an object",
  "only downloaded models in the list, clicks on the picture -> a mask, points taken away, undo, a model that needs one more file",
  [app("test_app_object_mask.py")], modes=BOTH, needs=("numpy",))
T("mask-track", "colour", "Logging: tracking an object when something comes between",
  "a corrected frame on the way, the AI process killed, the video memory full, going on with another GPU; the masks are where the object is",
  [app("test_app_mask_track.py")], modes=BOTH, needs=("numpy",))
T("title-follow", "colour", "A title that follows a tracked object",
  "it keeps its distance on every frame, also when the clip is moved or cut, its track hidden or the object corrected; export = preview, undo, stop, keyframes, size, smoothness, a smaller clip",
  [app("test_app_title_follow.py", env={"GCS_RENDER_TAP_FRAMES": "192,202,212,222,232,242"})], modes=BOTH, needs=("numpy",))
T("objects", "colour", "Logging: the Objects tab",
  "clicks on the Clip Monitor, whole clip or In-Out, finished parts are never made again, stop, lost, own undo, names, delete, saved by themselves (also in the middle of a tracking), masks without an object brought back, marks in the bins, memory warning",
  [app("test_app_objects.py")], modes=BOTH, needs=("numpy",))
T("mask-ai", "colour", "AI tools: the objects of the recordings",
  "list, click, track (also without waiting), change, delete; used by a node and by a title; refusals, a locked track, one AI undo step each",
  [app("test_app_mask_ai.py")], modes=BOTH, needs=("numpy",))
T("mask-fine", "colour", "Fine edges of an object",
  "no model: said; stop, go on, only the object changes, export = preview, off / on / undo, clicks and tracks get theirs by themselves",
  [app("test_app_mask_fine.py", env={"GCS_RENDER_TAP_FRAMES": "175,196,224,249"})], modes=BOTH, needs=("numpy",))
T("mask-grade", "colour", "Colour tab: an object mask limits its node",
  "the mask is that of the shown frame (trimmed, faster clips), export = preview, undo, split, other media, the palette, a corrected object, Edit in Logging, saved, a copied project, the list of files",
  [app("test_app_mask_grade.py", env={"GCS_RENDER_TAP_FRAMES": "175,176,182,189,196,203,207,208,209,210,211,212,213,214,217,224,231,238,245,249"})], modes=BOTH, needs=("numpy",))
T("node-effects", "colour", "Blur, Mosaic, Sharpen, Glow, Vignette, Film Grain: Effects tab and colour nodes",
  "the same picture in both places, a moving slider = the stored value, export = preview, keyframes, windows, the palette, undo, AI",
  [app("test_app_node_effects.py", env={"GCS_RENDER_TAP_FRAMES": "176,190,205,220,240"})], modes=BOTH, needs=("numpy",))
T("alpha-output", "colour", "Colour tab: a node's key as the clip's transparency",
  "the clip below shows through, Flip / Position and Zoom / nested timeline, export = preview, the blue link by mouse, undo, not on the timeline's grade, AI",
  [app("test_app_alpha_output.py", env={"GCS_RENDER_TAP_FRAMES": "176,205,240"})], modes=BOTH, needs=("numpy",))
T("track-between", "colour", "Colour tab: a part of a clip in front of the tracks above (Track Between), the pictures",
  "as with a second copy on top: effects, speed, fade, transitions, nested timeline, more tracks; export = preview; jumps, playing and edits in any order",
  [app("test_app_track_between.py", env={"GCS_RENDER_TAP_FRAMES": "176,190,205,226,240"})], modes=BOTH, needs=("numpy",))
T("between-node", "colour", "Colour tab: the Track Between node",
  "always the last node, its palette, a tracked object and where it is not tracked, split, undo, export = preview, not on a title or the timeline, AI",
  [app("test_app_between_node.py", env={"GCS_RENDER_TAP_FRAMES": "176,190,203,217,231,245"})], modes=BOTH, needs=("numpy",))
T("media-node", "colour", "Colour tab: a picture from a file in the grade (Media node)",
  "place, size, transparency, blend mode, keyframes, a missing file, nested timeline, on the timeline's grade, export = preview, node editor, undo, AI",
  [app("test_app_media_node.py", env={"GCS_RENDER_TAP_FRAMES": "176,205,240"})], modes=BOTH, needs=("numpy",))
T("timeline-grade", "colour", "Colour tab: the grade of the whole timeline",
  "Clip / Timeline choice, one undo step, keyframes, export = preview, inside another timeline, saved, AI",
  [app("test_app_timeline_grade.py", env={"GCS_RENDER_TAP_FRAMES": "12,40,77,100,137,180,205"})], modes=BOTH, needs=("numpy",))
T("timeline-monitor", "timeline", "A timeline in the clip monitors",
  "own and linked, Editing and Logging: picture, play, In/Out, Clip Information; Half inside a nested one; the switching mark",
  [app("test_app_timeline_monitor.py")], modes=BOTH, needs=("numpy",))
T("clip-speed", "timeline", "Clip speed",
  "dialog, pictures and pitch at 2x, 0.5x, 1.25x, render = preview, trim, split, fades, keyframes, transitions, AI",
  [app("test_app_clip_speed.py", env={"GCS_RENDER_TAP_FRAMES": ",".join(map(str, range(226)))})], modes=BOTH, needs=("numpy",))
T("clean-voice", "timeline", "Clean Voice (the effect that takes noise out from behind a voice)",
  "made once in the cache, Strength, trim, split, speed, inside a timeline, export refused while it is missing, failure, cancel, long recordings",
  [app("test_app_clean_voice.py")], modes=BOTH, needs=("numpy",))
T("nested-ui", "timeline", "Timelines dragged, pasted and opened with the mouse",
  "from the Timelines tab, copy and paste, double click, refusals, Automatic size",
  [app("test_app_nested_ui.py")], modes=BOTH, needs=("numpy",))
T("nested-live", "timeline", "A timeline inside another in the preview",
  "playing, Preview Scale, scrubbing, replaced while paused and playing, nothing left after closing",
  [app("test_app_nested.py", env={"NESTED_PART": "live"})], default=False, modes=BOTH, needs=("numpy",))
T("cpu-mode", "timeline", "CPU chosen in the top bar: nothing uses the GPU",
  "switched with a project open, opened and played in it, switched back; the elements made are read from GStreamer's log",
  [app("test_app_cpu_mode.py", env={"GST_DEBUG": "GST_ELEMENT_FACTORY:4", "GST_DEBUG_NO_COLOR": "1",
                                    "GST_DEBUG_FILE": "{work}/elements.log"})], needs=("gpu", "numpy"))
T("preview-scale", "effects", "Half / Quarter preview looks like Full",
  "every scene grabbed at Full, Half, Quarter and compared", [app("test_app_preview_scale.py")],
  needs=("numpy",))

# -- transitions -------------------------------------------------------------
T("transition-panel", "transitions", "The Transition tab: types as cards that play their transition",
  "every wipe's card against the preview, change in place, undo, search, favourites, widths, locked track, sound",
  [app("test_app_transition_panel.py")], modes=BOTH, needs=("numpy",))
T("wipe-preview", "transitions", "Wipes look the same in preview and render",
  "preview grabs and render taps inside three transitions", [app("test_app_wipe.py", "probe")],
  needs=("numpy",), parts={w: ["probe", w] for w in ("crossfade", "bar-wipe-lr", "clock-cw12")})
T("wipe-params", "transitions", "Wipe softness and direction edited in place",
  "parameter edits change the running transition", [app("test_app_wipe.py", "params")], needs=("numpy",))
T("wipe-live", "transitions", "Seek, play and change the type across a wipe",
  "scrub, step, play, fade -> wipe -> wipe, undo", [app("test_app_wipe.py", "live")], needs=("numpy",))

# -- proxy and cache ---------------------------------------------------------
T("proxy-variants", "proxy-cache", "Proxy sets: add, generate, switch, delete",
  "several resolution / format sets, saved and reloaded", [app("test_app_proxy_variants.py")], timeout=1500)
T("proxy-prompt", "proxy-cache", "Missing proxies question on project open",
  "Later / Resume / Disable, and the per-project pause setting", [app("test_app_proxy_prompt.py")])
T("proxy-pause-playback", "proxy-cache", "Proxy generation pauses during playback",
  "the running encode is suspended and continued", [app("test_app_proxy_playback_pause.py")], alone=True)
T("cache-tab", "proxy-cache", "Project Settings, Cache tab",
  "sizes per kind, empty one kind, nothing outside is deleted", [app("test_app_cache_tab.py")])

T("pause-position", "timeline", "Pausing playback",
  "neither the picture nor the playhead steps back; the playhead is on the frame that is seen; between two frames too the same picture stays, and the export has it", [app("test_app_pause_position.py", env={"GCS_RENDER_TAP_FRAMES": "180,195,210,230"})], modes=BOTH, alone=True)
T("track-lock", "timeline", "Locked tracks cannot be edited",
  "padlock, every writer and AI tool refuses, multi-clip operations skip, saved", [app("test_app_lock.py")])
T("clipboard", "timeline", "Cut / Copy / Paste of clips and Paste Attributes",
  "tracks, transitions, other timeline, refusals, keys, menu, dialog", [app("test_app_clipboard.py")])
T("push", "timeline", "Push: paste and bin drag move clips",
  "button, modes, P key, paste, bin drag", [app("test_app_push.py")])
T("drop-magnet", "timeline", "A bin drag near a clip's edge goes onto it",
  "start and end edge, near and a little over, Push off and on", [app("test_app_drop_magnet.py")])
T("unread-file", "timeline", "A file still being read is not placed by guesses",
  "drag, paste, possible as soon as it is read, second attempt after a timeout",
  [app("test_app_unread_file.py", env={"GCS_METADATA_HOLD": "{work}/hold", "GCS_METADATA_TIMEOUTS": "1,20000"})])
T("clipboard-areas", "timeline", "Copy / Paste in effect stack, keyframe editor, bin, Colour",
  "the keys follow the area clicked last", [app("test_app_clipboard_areas.py")])
T("history", "timeline", "Edit menu, History window and tab, history kept after exit",
  "menu items and keys, jump to a version, filter, files in the cache", [app("test_app_history.py")])

T("clip-monitor", "timeline", "Clip Monitor: playback bar, In / Out, to the timeline",
  "click and drag on the bar (Editing and Logging), mark keys and handles, placing the marked part",
  [app("test_app_clip_monitor.py")])

T("transcript-search", "timeline", "Find in Transcripts", "what is said in all files: words, accents, the Clip Monitor and the timeline there",
  [app("test_app_transcript_search.py")])
T("transcript", "timeline", "Transcript tab under the Clip Monitors (a stand-in for the recogniser)",
  "lines and silences, click, several lines, Set In, Set Out, Set In/Out, cancel, no speech, a crash, no GPU, the files, subtitles, Insert, Append, correcting, undo, search, Logging",
  [app("test_app_transcript.py")], modes=BOTH)
T("subtitles", "timeline", "Subtitle tracks",
  "made from transcripts, mouse edits, update after a cut, undo, .srt, save and load, the monitor",
  [app("test_app_subtitles.py")], modes=BOTH)
T("problem-report", "windows", "Report a Problem, and the notice after a crash",
  "log of each start, a crash, a kill and an orderly end, the window, private data out, zip, project, log folder",
  [app("test_app_problem_report.py")])
T("saved-settings", "timeline", "Settings after a restart",
  "read back in the type expected, the height of the Colour page's palettes",
  [app("test_app_saved_settings.py")])
T("virtual-clips", "timeline", "Virtual > Timeline clips and the jumps to and from it",
  "mirror of all timelines, no leak into the file, monitor part view, drag, context menu jumps, 2000 clips",
  [app("test_app_virtual_clips.py")])
T("bin-filter", "timeline", "Filter of the Project Bin: names, what is said, effects, used",
  "words and switches, folders open and back, tabs, new files, reveal, Logging",
  [app("test_app_bin_filter.py")])
T("clip-parts", "timeline", "In to Out playback and the used parts in the clip monitors; whole file from Virtual",
  "play In-Out, previous / next In, one part drawn, more counted, monitor menu, workspace tabs, Logging",
  [app("test_app_clip_parts.py")])
T("generators", "timeline", "Generators tab of the Project Bin; Transition and Title tabs beside the Clip Monitor",
  "Title dragged to an empty place, not onto a clip, nothing is pushed away; double click opens its settings, a transition's click its own, a file the monitor",
  [app("test_app_generators.py")])
T("bin-drag", "timeline", "Project Bin: files and folders dragged into folders",
  "onto a folder, a file in it, the empty place; not into itself; clips keep their source",
  [app("test_app_bin_drag.py")])

T("stabilise-tab", "timeline", "Stabilisation tab of Logging and its collapsible left side",
  "values typed and dragged, extras off, In to Out, its own models tab, the side closed and opened",
  [app("test_app_stabilise.py")], needs=("numpy",))

T("stabiliser", "timeline", "Stabilisation tab: versions made and managed",
  "stopped, a part made with its sound, other values from the same movement, a name, full size without models, the bin, deleted",
  [app("test_app_stabiliser.py")], needs=("numpy",))

T("picture-parts", "timeline", "Stabilisation tab: the parts of the picture",
  "no model, found and drawn in their colours, a part switched off, distances, corrected by a click, taken back, saved with the project, another model",
  [app("test_app_picture_parts.py")], needs=("numpy",))

# -- windows -----------------------------------------------------------------
T("esc-windows", "windows", "Esc closes every window like Cancel",
  "a real Esc key on every window and dialog", [app("test_app_esc_windows.py")])
T("update-notice", "windows", "Notice about a newer release",
  "local fake release list: newest wins, skip, later, off, once a day, no network", [app("test_app_update_notice.py")])
T("timeline-wheel", "edit", "Mouse wheel over every part of the timeline",
  "real wheel events: tool row, ruler with its corner, track headers, tracks, Effects too; Colour: the pictures and the small timeline", [app("test_app_timeline_wheel.py")])
T("ai-models", "windows", "Settings > AI > Models: download, check, delete",
  "own file server: resume, wrong and unsafe files, no network, two windows, the runtime goes with the last model",
  [app("test_app_ai_models.py")])
T("ai-half", "windows", "AI models: the faster version with 16-bit numbers",
  "made here and run by the real ONNX Runtime, the choice, the advice by video memory, each deleted alone, the original downloaded again",
  [app("test_app_ai_half.py")], needs=("numpy",))
T("ai-worker", "windows", "AI models run in a process of their own",
  "real ONNX Runtime: the GPU chosen in the top bar, CPU mode without any GPU library, fall back, crash, time-out, end of the editor",
  [app("test_app_ai_worker.py")])
T("new-project-early", "windows", "New project right after the start keeps its edits",
  "project created while the Editing page still loads: timeline made, clips saved",
  [app("test_app_new_project_early.py")])
T("bin-rows", "windows", "Every project bin item has a drawn row",
  "files added while the Editing page loads or is just shown", [app("test_app_bin_rows.py")])
T("settings-guard", "windows", "Unsaved changes question in Project Settings",
  "Cancel / X / Esc ask only when something changed", [app("test_app_settings_guard.py")])
T("canvas-surround", "windows", "Canvas edge visible on a black picture",
  "monitor surround colour and the dashed frame option", [app("test_app_canvas_surround.py")],
  needs=("numpy",))

# -- render and export -------------------------------------------------------
T("render-preview-match", "render-export", "Rendered file looks like the preview",
  "preview grabs against files from x264 and the hardware encoders", [app("test_app_render.py", "equiv")],
  modes=BOTH, timeout=1500, needs=("numpy",))
T("render-range", "render-export", "Export of a part, and of any timeline",
  "From - to frames and sound against the whole export; not active timelines", [app("test_app_render_range.py")], modes=BOTH)
T("render-stress", "render-export", "Repeated renders with cancel while playing",
  "several render jobs, one cancelled; output checked", [app("test_app_render.py", "stress")],
  timeout=1800, default=False, needs=("numpy",), alone=True)
T("render-gl-backends", "render-export", "GL rendering on every graphics backend",
  "GStreamer Editing Services renders on NVIDIA, Mesa and software GL (no app)",
  [sh("tests/render_equiv/run_ges.sh", env={"GCS_RENDER_EQUIV_OUT": "{work}/ges"})], timeout=1800,
  needs=("numpy",), build=("ges",), parts={b: [b] for b in ("gpu-nvidia", "gpu-mesa", "llvmpipe")})
T("nle-qos-time", "timeline", "A late part of a timeline is told its own time",
  "lateness events inside a GStreamer composition of three clips (no app)",
  [sh("tests/nle_qos/run.sh")], modes="cpu", timeout=120, build=())
T("pulse-teardown", "timeline", "The sound output is taken down while it is asked",
  "GStreamer's fix for a race that aborted the program; nothing is played",
  [sh("tests/pulse_teardown/run.sh")], modes="cpu", timeout=120, build=())
T("ges-positioner-deadlock", "render-export", "Play on pictures with a keyframed size",
  "seek, play and pause over and over with GStreamer Editing Services (no app); a hang prints all stacks",
  [sh("tests/ges_deadlock/run.sh", "300")], modes=BOTH, timeout=180, build=())

# -- GPU against CPU ---------------------------------------------------------
T("grade-match", "gpu-cpu-match", "Grade corrector: GPU result equals CPU result",
  "about 65 parameter points on two inputs", [sh("tests/gpu_equiv/grade.sh", "gpu")],
  needs=("gpu",), build=("equiv",), parts={b: [b] for b in BACKENDS})
T("grade-graph-match", "gpu-cpu-match", "Grade node graph: GPU result equals CPU result",
  "node graphs, old-format compatibility, defaults, direction of each control",
  [sh("tests/gpu_equiv/gradegraph.py", "gpu", "all")], timeout=1800, needs=("gpu",), build=("equiv",),
  parts={p: ["gpu", p] for p in ("graphs", "matte", "keys", "compat", "defaults", "direction")})
T("node-thumbnails", "gpu-cpu-match", "Node thumbnails of the Colour tab",
  "thumbnails from the GPU and CPU grade elements",
  [sh("tests/gpu_equiv/run.sh", "gpu", env={"GCS_EQUIV_BIN": "thumbs"})], needs=("gpu",), build=("equiv",),
  parts={b: [b] for b in BACKENDS})
T("export-yuv-rounding", "gpu-cpu-match", "CPU export converts colours without a bias",
  "gcsrgbtoyuv against the exact BT.709 formula in every output format", [sh("tests/cpu_yuv/run.sh")],
  modes="none", build=())
T("wipe-mask-match", "gpu-cpu-match", "GPU wipes equal the CPU wipes, all 64 types",
  "gccwipe against smptealpha, pixel by pixel", [sh("tests/wipe_equiv/run.sh", "{hwegl}")],
  modes="none", timeout=1800, needs=("hw-egl",), build=("wipe",),
  parts={b: [b] for b in ("gpu-nvidia", "gpu-mesa", "llvmpipe")})

# -- AI control (MCP) ---------------------------------------------------------
for _id, _script, _title, _desc, _kw in (
        ("mcp-transport", "transport", "AI connection: relay and per-window server",
         "start-up, discovery, stale files, several windows", {"alone": True}),
        ("mcp-approval", "approval", "Asking before an AI client may connect",
         "allow, deny, queueing, no focus stealing", {}),
        ("mcp-pause", "pause", "Pausing the AI", "pause button stops every tool except get_status", {}),
        ("mcp-settings", "settings", "Settings, AI page", "real clicks on every control", {}),
        ("mcp-read", "read", "AI read tools", "checked against the app's own data, with speed limits",
         {"alone": True}),
        ("mcp-timeline", "timeline", "AI get_timeline tool", "compact timeline, filters, paging, speed",
         {"alone": True}),
        ("mcp-timelines", "timelines", "AI tools for several timelines", "create, switch, rename, delete", {}),
        ("mcp-edits", "edits", "AI edit tools", "typed edits, playhead, keyframes, busy guard", {"timeout": 1500}),
        ("mcp-import", "import_clip", "AI import media and add clips", "import_media, add_clip(s), remove",
         {"timeout": 1500}),
        ("mcp-keyframe-gestures", "keyframe_gestures", "Keyframe editor mouse gestures",
         "one undo step per gesture, snapping, axis lock", {}),
        ("mcp-preview", "preview", "AI preview frames", "preview_frame pixels, timing, playhead restore",
         {"modes": BOTH}),
        ("mcp-audio", "audio", "AI measures sound", "loudness, clipping, silences and beats of files, clips and the mix; against ffmpeg and the export", {}),
        ("mcp-transitions", "transitions", "AI adds, changes and removes transitions", "the UI's rules: slide, ripple, linked sound, locks, refusals; one undo step", {}),
        ("mcp-subtitles", "subtitles", "AI: transcripts and subtitle tracks", "transcribe, read, search; create, edit, update, delete; refusals, one undo step", {}),
        ("mcp-bin-folders", "bin_folders", "AI tidies the bin", "empty folders, moving files and folders; ids, clips and the saved file stay; refusals change nothing", {}),
        ("mcp-studio", "studio", "AI renders, LUTs and AI models", "settings and refusals, a real render, never over a file; import, rename, export, delete LUTs; models only with the user's yes", {}),
        ("mcp-project", "project", "AI: project, tracks, proxies, monitor, files", "move and trim by numbers, lock and rename, proxies, the Clip Monitor, export and import, save, new and open; refusals change nothing", {}),
        ("mcp-bin-frames", "bin_frames", "AI looks at files in the bin", "contact sheet and separate pictures: right moment, rotation, folder pages, refusals",
         {"modes": BOTH}),
        ("mcp-colour", "colour", "AI and the Colour workspace", "preview_frame while grading, user moves",
         {"modes": BOTH})):
    T(_id, "ai-mcp", _title, _desc, [mcp("test_mcp_%s.py" % _script)], **_kw)

T("mcp-audio-long", "ai-mcp", "AI measures 10 minutes of sound", "speed, progress, cancelling, playback goes on",
  [mcp("test_mcp_audio.py", "--long")], alone=True)

# -- stability ---------------------------------------------------------------
T("uaf-canary", "stability", "Is the GStreamer crash workaround still needed?",
  "runs the app without the workaround and expects the known crash (long; see the script header)",
  [sh("tests/uaf_canary/uaf_canary.sh")], timeout=6000, alone=True, default=False)
