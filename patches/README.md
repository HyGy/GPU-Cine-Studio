# Local patches to GStreamer

`gstreamer/` is gitignored (it is a local 1.28.8 build made by
`scripts/build-gstreamer.sh`). Patches that the app depends on live here so the
tree can be rebuilt from scratch. They modify GStreamer Editing Services and are
under its license, LGPL-2.1-or-later.

## ges-gl-mode.patch  (gst-editing-services)

Adds a GL mode to GES: a video track created while `GES_GL_MODE=1` is set
composites with `glvideomixer`, its clip source chain is
`glupload ! glcolorconvert` (instead of videoconvert/videoflip/videoscale/
videoconvert) and crossfades/fade-ins are plain GL alpha blends (pad blend
functions) instead of `smptealpha` + CPU `compositor`. Wipes keep
`smptealpha` behind a gldownload/glupload bracket. Without the env var GES
behaves exactly as upstream. The mode is stored per track at creation, so a
GL preview timeline and a CPU export timeline can coexist.

It also pins each video transition's output to the track's `restriction-caps`
via an internal `capsfilter` (`ges-video-transition.c`). Without it the
transition's internal mixer negotiates its output at the sources' natural
size, which for a (smaller) preview proxy is far below the project size - the
main mixer then draws that frame in the top-left corner of the project canvas
on the first play after switching Original -> proxy.

The GL source chain also gets `glvideoflip video-direction=auto` (needs
graphene at GStreamer build time, `libgraphene-1.0-dev`), so the
image-orientation tag of phone footage is applied like CPU mode's
`videoflip`; its `video-direction` is exposed as a child property so
`ges-video-uri-source.c` swaps the natural size of 90-degree clips in GL mode
too. Without glvideoflip the orientation is ignored (a warning is logged).

For rendering a GL-mode timeline, `GESPipeline` gets a `render-video-filter`
property (`ges-pipeline.c`): an element inserted between the video track's tee
and encodebin, whose src caps (not the track's GLMemory caps) are used to
request the encodebin pad. The app sets it to `glcolorconvert ! GLMemory
NV12/I420 bt709 ! gldownload` (RenderEngine.cpp), so the export runs the same
GL graph as the preview and converts RGBA->YUV once. Without the filter a GL
track linked to encodebin stalls silently. The app treats a libges without
this property as unpatched (src/core/GlTimeline.h).

`scripts/build-gstreamer.sh` clones GStreamer 1.28.8 and applies every
`patches/*.patch` before building. To apply it to an existing tree by hand and
rebuild only GES:

    cd gstreamer/src && git apply ../../patches/ges-gl-mode.patch
    ninja -C build subprojects/gst-editing-services/ges/libges-1.0.so.0.2808.0

Then install libges atomically (write a temp file next to the installed
library and `mv` it over it; never overwrite a library a running process has
mapped). The app side is src/core/GlTimeline.h (GCS_GL_TIMELINE=0 turns GL
mode off).

## ges-gl-mode.patch.new  (PENDING: GPU wipes with `gccwipe`)

A revision of `ges-gl-mode.patch`: the same patch plus a few lines in
`ges-video-transition.c` (`diff ges-gl-mode.patch ges-gl-mode.patch.new` is
about 65 lines). `scripts/build-gstreamer.sh` only applies `*.patch`, so this
file is ignored until the swap below replaces `ges-gl-mode.patch` with it.

What it changes: in GL mode, when the application has registered the element
`gccwipe` (src/core/gl/gstglwipe.c, the GPU version of `smptealpha`), every
video transition - wipes AND dissolves - gets `gccwipe` on its B side and
nothing on its A side, all in GL memory. Until now every GL-mode transition ran
`gldownload ! videoconvert ! smptealpha ! glupload` on both sides, on the CPU,
even a plain dissolve. (The old patch's `gl_fade` shortcut for dissolves never
triggered, because GES creates a transition's element before it assigns the
transition type, and it refused fade -> wipe changes; this patch removes that
dead code.) When `gccwipe` is not registered, or in CPU mode, nothing changes:
the CPU bracket with upstream `smptealpha` is used as before.

The `gccwipe` contract the patch relies on (the interface of `smptealpha`, so
the existing driving code in `ges-video-transition.c` is unchanged):

- Properties `type` (int, smptealpha's numbering), `invert`, `border`,
  `depth` (1..23) and `position` (controllable, synced on the buffer's STREAM
  time). `priv->smpte` stays a borrowed pointer exactly as for smptealpha (the
  bin owns the element; the patch adds no ref/unref); the `invert`/`border`
  children properties and the `position` control source work unchanged. B's
  position runs 1 -> 0, A is not driven (it has no element: an exact copy).
- `position` 0 (dissolves, the end of a wipe) is an exact copy of the input
  (RGB and alpha bit-identical). A dissolve resets B's type to bar-wipe-lr so
  this also holds after an in-place wipe -> dissolve change.
- Border 0 (all the application ever sets): alpha and RGB are bit-identical to
  smptealpha's, for all 62 wipe types, both invert settings, every position and
  any size (tests/wipe_equiv, tests/render_equiv/wipe_matrix.py). Border > 0:
  float arithmetic, within 1 level of alpha.
- One deliberate deviation: smptealpha's mask drawing (gst-plugins-good smpte/)
  never writes the last row of the mask for 27 of the 64 types (barndoor-v/h
  also the last column at odd sizes), so on the CPU path that 1-pixel line shows
  uninitialised heap memory, different every run. gccwipe fills those pixels
  from their neighbour.
- Fade <-> wipe type changes on a live transition are plain type/position
  changes (the old "a fade transition cannot be turned into a wipe" refusal is
  gone with the dead `gl_fade` code).

Swap procedure (by hand; close every running GPU Cine Studio first, a running
process keeps the old libges mapped; the new libges needs an application build
that registers `gccwipe`, i.e. one built from a tree with src/core/gl/gstglwipe.c):

    cd gstreamer/src
    git apply --reverse ../../patches/ges-gl-mode.patch
    git apply ../../patches/ges-gl-mode.patch.new
    ninja -C build subprojects/gst-editing-services/ges/libges-1.0.so.0.2808.0
    L=../install/lib/x86_64-linux-gnu
    cp $L/libges-1.0.so.0.2808.0 $L/libges-1.0.so.0.2808.0.old        # backup
    cp build/subprojects/gst-editing-services/ges/libges-1.0.so.0.2808.0 $L/.libges.new
    mv $L/.libges.new $L/libges-1.0.so.0.2808.0                        # atomic
    cd ../.. && mv patches/ges-gl-mode.patch.new patches/ges-gl-mode.patch

Then rebuild the app (./build.sh) and start it. Do not move a staging prefix
into place (plugin paths are compiled into it).

Rollback (if the new libges misbehaves; close every app instance first):

    cd gstreamer/src
    git apply --reverse ../../patches/ges-gl-mode.patch          # the new one, now in place
    git -C ../.. show <commit before the swap>:patches/ges-gl-mode.patch | git apply
    L=../install/lib/x86_64-linux-gnu
    cp $L/libges-1.0.so.0.2808.0.old $L/.libges.back
    mv $L/.libges.back $L/libges-1.0.so.0.2808.0                 # atomic, never cp over a mapped .so
    cd ../.. && git checkout <commit before the swap> -- patches/ges-gl-mode.patch

`libges-1.0.so.0.2808.0.old` is the backup the swap made (the old library
itself, so the rollback needs no rebuild); the two patch commands only bring the
source tree back in line with it. Do not delete the .old file before the new
library has proven itself. An app built from the new tree also starts with the
old libges: `gccwipe` is then simply unused (transitions use the CPU bracket
again).

## qml6-x11-egl.patch  (gst-plugins-good, ext/qt6)

`qml6glsink` assumed GLX whenever Qt runs on the `xcb` platform, so with
`QT_XCB_GL_INTEGRATION=xcb_egl` it failed with "cannot wrap qt OpenGL context".
The patch uses EGL when the current context is not a GLX one. EGL is needed for
zero-copy VA-API preview: GLX cannot import the decoder's DMABufs.

Since glupload-tiled-dmabuf.patch the app selects EGL on X11 itself when the
machine has an Intel/AMD GPU and no NVIDIA driver (`src/main.cpp`);
`QT_XCB_GL_INTEGRATION=xcb_glx` forces GLX back.

## glupload-tiled-dmabuf.patch  (gst-plugins-base, gst-libs/gst/gl)

Zero-copy upload of VA-API decoder output in desktop GL. Upstream `glupload`
imports tiled NV12/P010 DMABufs only as external-oes textures (GLES), so in
desktop GL every decoded frame went through system memory, which saturates a
small iGPU in 4K (Intel N100: ~100% render load instead of ~12%).

- The planes are imported one by one (R8 + GR88, R16 + GR1616) with the tiling
  modifier and converted by the same shader as raw uploads: the picture is
  bit-identical to the system memory path. Only Intel's uncompressed tilings
  (X, Y, Yf, 4) are enabled; every other modifier behaves as upstream. AMD is
  untested.
- The decoder gets its surface back only after a `glFlush`. Without it the
  decoder overwrites surfaces whose GL reads are still queued and later
  pictures show up in place of earlier ones.

It works together with `ges-uri-source.c` in ges-gl-mode.patch: in GL mode GES
answers the caps query a VA decoder makes while decodebin has it unlinked
("autoplug-query") with what the source's own glupload accepts. Without that
the decoder picks system memory before it is linked and stays there.

Install `libgstgl-1.0.so.0.2808.0` the same atomic way as libges.

## glcolorconvert-downscale.patch  (gst-plugins-base, ext/gl) + preview-divisor in ges-gl-mode.patch

Early downscale for the Half / Quarter preview. The frame used to be scaled
after everything was composited at full size, so Half cost more than Full.

- `glcolorconvert` gets `downscale` = N (and `downscale-min-width/-height`, so
  a small proxy is not shrunk below what is needed): the YUV -> RGBA pass writes
  a 1/N size frame. N = 1, the default, is upstream behaviour.
- `GESTrack:preview-divisor` (GL mode video tracks, default 1): the track and
  its transitions output 1/N of the restriction caps, each source converts at
  1/N of its natural size. The frame positioner keeps project coordinates and
  scales only what it writes into each buffer's composition meta, so mixers,
  saved transforms and keyframes need no change.
- Change it only while nothing is streaming (the app goes through READY):
  otherwise elements negotiate against a mix of sizes and stop with
  not-negotiated.
- Exports never set it. Full size output is byte-identical to before.
- Without the patches the app scales after compositing, as before.

Test: `tests/render_equiv/test_app_preview_scale.py`.

Install `libgstopengl.so` (in `gstreamer-1.0/`) the same atomic way.

## Interlace mode in GL mode (gstframepositioner.c in ges-gl-mode.patch)

In GL mode the frame positioner hands frames on as progressive. `deinterlace`
passes GL/CUDA memory through untouched, and the mixers refuse any other
interlace mode: such a clip was black in transitions and under titles. NVDEC
reports "mixed" for progressive HEVC too when the stream does not state its
scan type (DJI 10-bit HEVC). Really interlaced footage in GPU memory is shown
woven, as a clip on its own already was.

## va-enc-colorimetry.patch  (gst-plugins-bad, sys/va)

`vah264enc` and `vah265enc` never wrote the colour description (matrix,
primaries, transfer, range) into the stream: `video_signal_type_present_flag`
stayed 0. The MP4 `colr` box had it, but readers that trust the HEVC stream
(ffprobe among them) reported "unknown", and other containers had nothing. The
patch fills the SPS VUI from the negotiated caps, as `nvh265enc` does. The
pictures are unchanged. Not fixed upstream (main, December 2026).

Rebuild and install only this plugin (atomically, see above):

    ninja -C build subprojects/gst-plugins-bad/sys/va/libgstva.so

Take the installed copy from `meson install --destdir <dir>`, which removes the
build tree RUNPATH.

Test: `tests/run_tests.sh render-gl-backends`.

## nle-nested-seek.patch  (gst-editing-services, plugins/nle)

Three upstream fixes of `nlecomposition` backported (the commits are listed at
the top of the patch; in main, not in 1.28.x up to 1.28.10). Without them a
timeline inside a timeline (`gessrc`) stopped on seeks: the inner composition
asked the outer one whether an initial seek would come, and was told yes after
it had already been sent. Drop the patch when moving to a GStreamer that has
all three.

Rebuild and install only this plugin (atomically, see above):

    ninja -C build subprojects/gst-editing-services/plugins/nle/libgstnle.so

## nle-qos-time.patch  (gst-editing-services, plugins/nle)

The picture stopped for good after the playback went from a clip into a nested
timeline, or past a join inside it, and that part was a little late to start.
The sink's "you are late" events count from the start of the playback, a part of
the composition from its own start; the composition should take off the
difference, but took off 0, so the part threw all its frames away to catch up
time it had not lost. Plain timelines have the same fault, less often. Not fixed
upstream (main, December 2026). Applied after nle-nested-seek.patch (the names
sort that way); rebuild and install like that one.

Test: `tests/run_tests.sh nle-qos-time` (GCS_GST_EXTRA_PLUGINS tries a plugin
before it is installed).

## nle-ready-actions.patch  (gst-editing-services, plugins/nle)

After a clip list was replaced the preview sometimes stood still for 5 s, until
the app's watchdog helped it on: a thread that still ran put a seek into the
composition's queue after going to READY had emptied it, and that seek waited
for data that a stopped pipeline never has. The queue is now emptied again when
no thread runs any more. Not fixed upstream (main, December 2026). Applied after
nle-qos-time.patch (the names sort that way); rebuild and install like that one.

Test: `tests/run_tests.sh replace-and-seek` (before: timeouts in about every
second run).

## pulse-teardown.patch  (gst-plugins-good, ext/pulse)

The app was aborted now and then when a clip list was replaced ("Assertion 'm'
failed ... pa_threaded_mainloop_lock()"): the sound output was asked for its
formats by one thread while another took it down. This is GStreamer's own fix,
commit ca8c28a20537 of main (merge request 12194, October 2026), without its
test; not in 1.28.8. Drop it when the project moves to a version that has it.

Rebuild `subprojects/gst-plugins-good/ext/pulse/libgstpulseaudio.so`.

Test: `tests/run_tests.sh pulse-teardown` (without the patch it aborts at once).

## ges-positioner-deadlock.patch  (gst-editing-services, ges/gstframepositioner.c)

Pressing Play on a clip with a keyframed size (Position / Zoom) could freeze the
app: the frame positioner set its capsfilter's caps under its own object lock,
and the notify that follows takes the lock of the parent bins, while the state
change held the bin's lock and waited for the positioner's. The patch does it
after the lock is released. Not fixed upstream (main, December 2026). Applied
after ges-gl-mode.patch (the names sort that way).

Rebuild and install libges as described for va-enc-colorimetry.patch.

Test: `tests/run_tests.sh ges-positioner-deadlock` (hangs within a few rounds
without the patch).

## videoconvert-thread-border.patch  (gst-plugins-base, video-converter.c)

videoconvert with two or more threads left a wrong line in NV12 -> ARGB pictures
where the parts of two threads meet (seen in CPU mode as thin horizontal lines).
About 5 % slower for that conversion; other format pairs are not affected. No
upstream fix found (December 2026).

Rebuild and install libgstvideo-1.0.so.0 as described for va-enc-colorimetry.patch.

Test: `tests/run_tests.sh nested-live:cpu` (9 of 11 checks without the patch).

## ges-transition-operator.patch  (gst-editing-services)

CPU timelines: dissolves were darker in the middle (two equal greys of 180 went
down to 136), in the preview and in the render. The per-buffer settings of a clip
overwrote the blending the transition had chosen. GL timelines are not affected.
Upstream 1.28.8 has it; no fix found by one web search (December 2026).

Rebuild and install libges as described for va-enc-colorimetry.patch.

## videorate-rate-base.patch  (gst-plugins-base, videorate)

For clips with another speed. `videorate rate=2` in front of a part of a file that
does not begin at 0 repeated its first picture for a while after every seek: one
place counts the media time from the output's base time instead of the input's.
Upstream main still has it (December 2026).

Rebuild and install libgstvideorate.so as described for va-enc-colorimetry.patch.
The sound of such clips needs the `pitch` element (soundtouch plugin of
gst-plugins-bad, libsoundtouch-dev).

Test: `tests/run_tests.sh clip-speed` (wrong pictures without the patch).

## whisper/own-vocabulary.patch  (whisper.cpp, not GStreamer)

Applied by `scripts/build-whisper.sh`. whisper.cpp takes the numbers of its
special tokens from the size of the vocabulary and expects one of Whisper's two.
47 of the BuzzASR models have a vocabulary of their own; the patch moves the
special tokens behind it. Models with Whisper's vocabulary are not affected.
