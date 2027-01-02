# GPU Cine Studio

A non-linear video editor for Linux, built on GStreamer / GStreamer Editing
Services (GES) with a Qt 6 / QML user interface. The timeline preview is
composited on the GPU (OpenGL) and decoding/encoding use the GPU's hardware
codecs where available.

![Editing workspace](docs/images/editing.jpg)

| Logging | Effects |
|---|---|
| ![Logging workspace](docs/images/logging.jpg) | ![Effects workspace](docs/images/effects.jpg) |
| **Colour** | **Render & Jobs** |
| ![Colour workspace](docs/images/colour.jpg) | ![Render workspace](docs/images/render.jpg) |

**[User manual](https://hygy.github.io/GPU-Cine-Studio/manual/)** (also as a [PDF](https://github.com/HyGy/GPU-Cine-Studio/releases/download/v20261227-alpha/gpu-cine-studio-manual.pdf))

## Status

**Early preview / alpha.** Expect bugs and project-format changes.

- Linux only (X11 or Wayland).
- Developed and tested on NVIDIA GPUs (NVDEC/NVENC/CUDA). Intel GPUs
  (VA-API) have been tested too; AMD uses the same way but has not been tried yet.
- Runs on GStreamer 1.28.8 with a small patch to GES (see
  [patches/](patches/README.md)); the build script below builds that version
  for you, without touching the system GStreamer.

## Features

- Project bin with folders, media metadata, clip monitor
- Multi-track timeline (video + audio tracks, linked A/V clips, track
  mute/solo/hide), snapping, zoom
- Editing: trim, split (one track or all tracks), ripple mode, delete
- Keyboard-driven editing on an "active track" (select/split/trim at the
  playhead, cut-to-cut navigation); all shortcuts are configurable
- Transitions: dissolve and SMPTE wipes, adjustable length
- Title clips
- Clip effects with keyframes: colour balance, gamma, curves and 3D LUT
  (GPU shaders), brightness/contrast and chroma key (GPU shaders; frei0r in CPU mode), image overlay,
  position/zoom, fade to/from black, volume
- Colour tab: per-clip node grade (primaries wheels, contrast, saturation,
  curves, 3D LUT) with waveform, RGB parade, vectorscope and histogram
  (see [Colour tab](#colour-tab))
- Audio mixer with per-track volume/pan and level meters, audio scrubbing,
  waveforms
- Proxy generation and proxy/original switching
- Hardware-accelerated render (NVENC, VA-API) with software fallback (x264,
  VP9, ...) to MP4/MOV/MKV/WebM
- Timeline export and import as OpenTimelineIO (`.otio`): the cut and dissolves
  for other editors; read back here with effects, grades and wipes
- Kdenlive project import (a subset: clips, tracks, common transitions and
  effects; unsupported items are listed in the import dialog)
- Undo/redo, autosave with crash recovery
- Notice about new releases: reads the public release list on GitHub at most
  once a day, sends nothing about you, downloads nothing; can be switched off
  in Settings > Updates
- Transcripts: what is said in a clip as text under the Clip Monitor, made on
  this computer; search, correct, set In/Out by the text, place it on the
  timeline, load and save `.srt` (see [Transcripts](#transcripts))
- Optional AI models that run on this computer (see [AI models](#ai-models))

## Colour tab

The Colour tab grades one clip at a time, DaVinci Resolve style. The layout
is: program monitor and scopes on top, a clip chooser in the middle (a thin
mini-timeline over a strip of clip thumbnails), the node editor and the node
inspector at the bottom. The normal timeline is not shown here; click in the
mini-timeline to seek, or click a thumbnail to jump to that clip and select
it (the selection also follows the playhead).

- **Nodes.** A clip's grade is a chain `Source -> 1 -> 2 -> ... -> Output`.
  A *corrector* node has Lift / Gamma / Gain / Offset colour wheels with a
  master slider and R/G/B numbers, Contrast, Pivot, Saturation, Temperature,
  Tint and a Curves page; a *LUT* node loads a `.cube` file with an intensity
  slider. The corrector's engine also has DaVinci Resolve's other Primaries
  adjustment controls (parameters `hue`, `lum-mix`, `color-boost`,
  `shadows`, `highlights`, the Log wheels `log-*`; formulas in `src/core/gl/gstgradecommon.h`):
  *Hue* rotates all hues around the luma axis (degrees, -180..180; Resolve's
  0..100 knob is (value - 50) * 3.6), *Lum Mix* (0..100) makes the
  per-channel adjustments (white balance, the R/G/B wheel parts) keep the
  luminance the master-only grade would give (default 100 as in Resolve;
  0 = independent channels), *Color Boost* (-100..100) is a
  vibrance that raises the saturation of low-saturation colours (negative:
  lowers that of saturated ones), *Shadows* / *Highlights* (-100..100)
  lift or darken only the dark / bright tones, black and white points
  kept. All but Lum Mix are neutral at 0. *Mid/Detail* raises or
  lowers the fine detail of the middle tones. These are
  approximations of Resolve's look, not its exact (unpublished) formulas.
  Nodes can be added (`+`, Add menu), reordered by dragging,
  switched on/off, and deleted with Delete; the whole grade has its own
  on/off switch. Double-click a wheel or slider to reset it. Dragging is live
  and one drag is one undo step.
- **Order.** The clip's effect list (Editing / Effects tab) runs first, the
  grade runs after it, then the tracks are composited. A curve, balance or
  LUT can live in the list and as a grade node at the same time. The MCP
  `copyEffectsFromClipId` copies the effect list only, not the grade. Preview and render use the same code.
- **Scopes.** Waveform (Rec.709 luma), RGB parade, vectorscope (Rec.709
  Cb/Cr, 75% colour-bar targets and the skin-tone line) and histogram
  (RGB + luma), computed from the program monitor frame. Pick the kind above
  the scope; the *2-up* button shows two scopes side by side. Scopes are
  computed only while the Colour tab is visible, on a background thread, at
  most 5 times per second during playback.
- **Copy / paste grades.** Right-click a thumbnail: *Copy grade*, *Paste
  grade*, *Remove grade*. Ctrl+click adds clips to the selection and
  Shift+click selects a range; paste and remove then apply to all selected
  clips as one undo step.
- **AI / MCP.** `get_clip` shows the grade as `grade` (`get_timeline`: `grades`),
  and `set_clip_grade` sets or removes it (undoable, validated).

The grade is stored with the clip's effects in the `.gpucs` file.

## AI control: hearing, transitions, looking at footage

An AI assistant connected over MCP can measure sound with `analyze_audio`:
loudness (EBU R128: integrated LUFS, range, true peak, a curve), clipping,
silences, and tempo with beat times. It measures a file of the bin, a clip's
part of its file, or the mix of the timeline as the export makes it. Nothing
is played, the preview is not touched; results are kept in the project's
`.cache/audio-analysis`. Beats are only reported when the rhythm is steady;
bar starts are not measured. `add_transition`, `set_transition` and
`remove_transition` do what the timeline's own buttons do, with the same rules
(Ripple, linked sound, locked tracks). `get_bin_frames` shows pictures of files
in the bin, as one contact sheet or separately, without using a monitor.

## AI models

Settings > AI > Models lists models that can be downloaded, tested and deleted.
The Colour tab uses them: the arrow beside the A button of the Primaries
chooses what A does - the built-in auto balance, AutoLUT ("AI Color Correction
by Mario Bock") or DeepLPF. The model looks at the
current frame and makes a 3D LUT, which gets a node of its own before the
selected one (one undo step). These LUTs are listed in Gallery > LUTs: drag one
onto a node of any clip, or bring in and export `.cube` files. They are stored
in the project's `luts` folder. Nothing is downloaded without a click; each file is
checked against a fixed SHA-256 and kept in
`~/.local/share/gpu-cine-studio/models` and `runtimes`. No picture leaves the
computer. The models run in a process of their own with
[ONNX Runtime](https://onnxruntime.ai) (downloaded with the first model), on
the GPU (Vulkan) or on the CPU: the page has a choice for each model, and one at
the top for all of them (at first: the GPU chosen in the top bar). When the GPU cannot be
used the CPU does the work and the result says why. In CPU mode nothing of the
GPU is loaded. Tested on NVIDIA and Intel, not yet on AMD.

The Stabilisation tab under the Clip Monitor (Logging) makes shaky recordings calm, without a
gyroscope: a motion model and a distance model look at every picture, from that the program
calculates how the camera turned and moved (row by row, as the sensor is read) and draws the
pictures as a calm camera would have seen them. Every try is a version in a list, small at
first; the good one is made in full size from the same movement. The lens comes from the
camera list when the file says which camera made it, else it is estimated. The versions are
H.264 files with 8 bits in the project's `stabilised/` folder. Looking at the movement takes
long (about half a minute per second of film on an RTX 4070 Laptop). The tab also finds the
parts of the picture - sky, road, water, vehicles and people, mountains, plants... - and shows
them in colours, or as a grid that lies on the ground and the walls and shows the distances;
a click corrects a part (that needs a SAM model); the stabilising does not use them yet.
Models: [SEA-RAFT](https://github.com/princeton-vl/SEA-RAFT) for the motion,
[Depth Anything V2](https://github.com/DepthAnything/Depth-Anything-V2) for the distance
(Base and Large not for commercial videos), UPerNet or
[EoMT](https://github.com/tue-mps/eomt) for the parts.

Project Settings > Cache lists everything the program makes in the project's folder,
with its size and place: cache files, transcripts, stills, LUTs, project files with their
copies. Settings > Cache does the same for what all projects share: models, prepared
files, log, reports, settings. What can be made again can be emptied there.

## Transcripts

The Transcript tab under the Clip Monitor (Editing and Logging) writes down what
is said in the clip. Choose the language and the model, then Transcribe. The
speech models ([Whisper](https://github.com/openai/whisper), about 100 languages,
190 MB to 1.1 GB) are downloaded once in Settings > AI > Models. No sound leaves
the computer.

[BuzzASR](https://huggingface.co/BuzzASR) is there too: Whisper large v3 trained
further for a single language, 102 of them, 3.1 GB each. Its makers' own numbers
are shown for every language; for about a quarter of them plain Whisper is the
better one. The makers' file is used as it is. It needs 4.8 GB of free video
memory; with less it is loaded with 8-bit numbers (about half).

[TinyASR](https://huggingface.co/TelegramMessenger/TinyASR) is the small one: packs
of a few dozen MB for one to four languages each, more than 70 languages in all. It runs on
the processor alone, many times faster than real time, and is less accurate than
the large Whisper, above all with noise or several voices. Choose the language
yourself, it does not detect it.

Transcribe is also in the menu of a timeline clip, of a file or folder in the
Project Bin, and in the Timeline menu (Transcribe Selected Clips). Timeline >
Transcribe All Files of the Project Bin, or the button on Render > Transcript
Queue, does every file with sound that has no text yet. The queue shows what
waits, what runs on which GPU, and what became of it. Files and timeline clips
with a transcript have a “t” mark. A clip can be transcribed with several models (the + button): every text
is kept, and the list beside the search field chooses the one in use. ⟳ does the
same model again. Several files
are done one after the other; files with a text have a mark in the Project Bin.

Click a line to go there, Shift+click or drag for several, double click to
correct it. Set In, Set Out and Set In/Out mark the part, Insert and Append put
it on the active track. The menu has Undo, `.srt` / `.vtt` loading (for example
YouTube's captions) and `.srt` saving. The texts are in the project's
`transcripts` folder. Noisy recordings and small languages give more mistakes:
read the text before you use it as a subtitle.

**Show on Monitors** puts the text over the picture of the Clip Monitor and the
Project Monitor (there: of the clips that are heard at the playhead). Place, font,
size, colour and background: Settings > Transcript. It is only for reading along,
the rendered video does not have it.

The work is done by [whisper.cpp](https://github.com/ggml-org/whisper.cpp) in a
process of its own, on the GPU (Vulkan) or on the CPU.
Tested on NVIDIA and Intel, not yet on AMD.

## Subtitles

Timeline > Create Subtitles from Transcripts makes a subtitle track above the
picture tracks: each line where its words are heard, as long as they last. Load
Subtitles takes an `.srt` / `.vtt` file, Add an Empty Subtitle Track begins from
nothing. A timeline has no subtitle track until you make one, and it can have
several, for example one for each language; the eye chooses the one that is shown.

Drag a line to move it, its edges to change its length, double click to change
the words, double click on an empty place to add one. Split and Delete work on
the selected line. After cutting or moving clips press ⟳: the lines follow their
words again, and what you corrected, moved or deleted stays so. The transcript
itself is never changed. The track's menu (⋯) has its look and `.srt` saving.

Subtitles are only in a rendered video if you choose it: Render > Subtitles, burnt
into the picture or as an `.srt` file beside the video.

## Video memory

While playing, finished pictures wait in front of the monitor so that a cut or a
wipe does not stop the picture. Settings > Playback > Preview buffer says how much
video memory they may take: 640 MB normally, less if the memory runs short, or 2
seconds of them whatever their size.

## Known limitations

- Clips play at one speed from start to end (10% - 1000%, forwards): no changing
  speed, no freeze frame, no reverse playback; no J/K/L shuttle.
- The AppImage contains no patent-encumbered software codecs; H.264/H.265
  software decoding and AAC audio need your distribution's codec packages
  (see [Codecs](#codecs)).
- Wayland: on Wayland desktops the app runs as a native Wayland client. It
  falls back to XWayland (the `xcb` Qt platform) automatically if the
  GStreamer `qml6` plugin was built without Wayland support. To force X11
  set `GCS_FORCE_X11=1` (or `QT_QPA_PLATFORM=xcb`), or tick Settings >
  Playback > "Force X11 (XWayland)" (takes effect after a restart). Native
  Wayland has been tested in a nested Weston compositor only; it is not yet
  verified on real hardware, in particular with the NVIDIA driver on a
  Wayland session.
- In CPU mode brightness/contrast and chroma key need the host's
  `frei0r-plugins`; on the GPU, preview and export do without it.

## Requirements

- Linux x86_64 with X11 or Wayland and OpenGL
- Qt 6.4+ (Quick, Quick Controls 2, Multimedia, DBus)
- GStreamer 1.28.8 with the GES patch from `patches/` (built by
  `scripts/build-gstreamer.sh`)
- Optional: NVIDIA driver (NVDEC/NVENC), VA-API driver, `frei0r-plugins`

## Building (Ubuntu 24.04 / Linux Mint 22)

1. Build dependencies:

   ```bash
   sudo apt install git build-essential cmake pkg-config ninja-build flex bison nasm \
       python3 pipx libglib2.0-dev libxml2-dev libgudev-1.0-dev libunwind-dev libdw-dev \
       libx11-dev libxext-dev libxv-dev libxi-dev libxrandr-dev libxdamage-dev libxfixes-dev \
       libx11-xcb-dev libgl-dev libegl-dev libgles-dev libgbm-dev libdrm-dev libwayland-dev \
       wayland-protocols libxkbcommon-dev libva-dev libvulkan-dev libpulse-dev libasound2-dev \
       libcairo2-dev libpango1.0-dev libgdk-pixbuf-2.0-dev libjpeg-dev libpng-dev libwebp-dev \
       libsoup-3.0-dev libcurl4-openssl-dev libbz2-dev zlib1g-dev libmpg123-dev libsoundtouch-dev \
       qt6-base-dev qt6-base-private-dev qt6-declarative-dev qt6-declarative-private-dev \
       qt6-shadertools-dev qt6-tools-dev-tools qt6-multimedia-dev qt6-wayland-dev \
       qml6-module-qtquick qml6-module-qtquick-controls qml6-module-qtquick-dialogs \
       qml6-module-qtquick-layouts qml6-module-qtquick-shapes qml6-module-qtquick-templates qml6-module-qtquick-window \
       qml6-module-qtqml-models qml6-module-qtqml-workerscript \
       qml6-module-qt-labs-folderlistmodel qml6-module-qt-labs-platform \
       frei0r-plugins
   pipx install meson     # GStreamer 1.28 needs meson >= 1.4; Ubuntu 24.04 ships 1.3
   ```

   Optional (otherwise meson downloads and builds them as subprojects):
   `libopus-dev libogg-dev libvorbis-dev libflac-dev libmp3lame-dev libvpx-dev
   libssl-dev libjson-glib-dev`.

2. GStreamer 1.28.8 + the GES patch, into `./gstreamer/install`
   (a few minutes on a fast machine; the system GStreamer is not touched):

   ```bash
   scripts/build-gstreamer.sh                    # --help for options
   scripts/build-gstreamer.sh --enable-patented  # also x264/x265/libav/fdk-aac/openh264
   ```

3. Optional, for the Transcript tab: whisper.cpp with GPU support, into
   `./external_libs/whisper` (needs `glslc libvulkan-dev`; several minutes):

   ```bash
   scripts/build-whisper.sh
   ```

   and TinyASR, into `./external_libs/tinyasr` (fetches a Rust compiler of its own
   if yours is older than 1.85):

   ```bash
   scripts/build-tinyasr.sh
   ```

4. The app, against that GStreamer:

   ```bash
   ./build.sh
   ```

   (`build.sh` uses `./gstreamer/install` when it exists; `GCS_GST_PREFIX=...`
   picks another prefix, `GCS_GST_PREFIX=` with an empty value the GStreamer
   `pkg-config` finds.) The version is the build date (YYYYMMDD); pass
   `-DBUILD_VERSION=...` to CMake for a fixed one.

5. Run it:

   ```bash
   ./run_new_gstreamer.sh
   ```

   `GCS_GST_PREFIX` and `GCS_BUILD_DIR` override the GStreamer prefix and the
   build directory. `GCS_GL_TIMELINE=0` turns the GPU (GL) timeline mode off.

## Reporting a problem

Help > Report a Problem... puts what is needed to find a fault into one .zip: the
messages of the last starts, where a crash or a freeze happened, version, system and
graphics card, settings and, if you tick it, the project (no media). You see every file
before it is saved. User name, home folder, keys, passwords and e-mail addresses are
taken out; names of media files and projects can be in it. The program sends nothing by
itself: add the file to an [issue](https://github.com/HyGy/GPU-Cine-Studio/issues), which
is public. After a crash the same window opens at the next start.

The messages are in `~/.config/gpu-cine-studio/logs`, one file for each of the last 10
starts (`GCS_RUN_LOG=0` turns them off). For developers: `scripts/read-crash-report.sh
REPORT.zip` turns the addresses of a crash into source lines, with the debug data that
`build_appimage.sh` keeps in `build-appimage/debug/`.

## AppImage

```bash
./build_appimage.sh [VERSION]
```

Bundles the app, Qt and the GStreamer prefix from step 2 (including the
patched GES) into `build-appimage/gpu-cine-studio-VERSION-x86_64.AppImage`.
GPU driver libraries (libGL, libEGL, libcuda, libva, ...) always come from the
host. Patent-encumbered software codecs are never bundled, even from a prefix
built with `--enable-patented` - the AppImage uses the host's instead (see
[Codecs](#codecs)).

## .deb

```bash
./build_appimage.sh [VERSION] && ./build_deb.sh [VERSION]
```

Makes a package for Ubuntu 24.04, Linux Mint 22 and others with the same Qt from the
same files. Our GStreamer goes to `/usr/lib/gpu-cine-studio` and is used only by this
program; Qt comes from the distribution.

`tests/packages/try_packages.sh OUT_DIR` tries both packages in fresh containers
(Docker), `tests/look/compare_look.sh PACKAGE` compares their look with a normal build.

## Codecs

The app contains no codec implementations of its own; everything goes through
GStreamer plugins, with GPU decoders/encoders (NVDEC/NVENC, VA-API) preferred.

**AppImage.** The AppImage bundles GStreamer 1.28 with all the patent-free
plugins (VP8/VP9, Opus, Vorbis, FLAC, MJPEG, ...) and the GPU codec plugins,
but not the patent-encumbered software codecs: gst-libav (FFmpeg), x264, x265,
OpenH264, fdk-aac and faad. For those it loads your distribution's own plugin
files - exactly this whitelist and nothing else of the host's GStreamer
(`libgstlibav.so`, `libgstx264.so`, `libgstx265.so`, `libgstopenh264.so`,
`libgstfdkaac.so`, `libgstfaad.so`, `libgstlame.so`, looked up in
`/usr/lib/x86_64-linux-gnu/gstreamer-1.0`, `/usr/lib64/gstreamer-1.0` and
`/usr/lib/gstreamer-1.0`; symlinked into
`~/.cache/gpu-cine-studio/host-gst-plugins/<fingerprint>`). The codec libraries those plugins
use (libavcodec, libx264, ...) come from the host as well, so the
distribution's FFmpeg version does not matter. Where the host codec libraries
need a library the AppImage also bundles (e.g. libmpg123), the host's copy is
used when it is at least as new as the bundled one; GStreamer and GLib
themselves always come from the bundle.

What needs them:

| Feature | Needs |
|---|---|
| H.264/H.265 playback | GPU decoder, or a software decoder (gst-libav, OpenH264) for files the GPU can't decode (4:2:2, 10-bit H.264, ...) and for machines without one |
| AAC audio playback (most MP4/MOV files) | gst-libav, faad or fdk-aac |
| MP4/MOV render | an H.264/H.265 encoder (NVENC/VA-API or x264/OpenH264) and an AAC encoder (gst-libav or fdk-aac) |
| Proxy generation | an H.264 encoder (GPU or software); without an AAC encoder proxy audio is stored as PCM |

MKV/WebM renders (Opus audio) work without any host codecs.

The app checks this at startup and shows what is missing together with the
install command for your distribution; **GPU Cine Studio > Settings > Codecs** shows the
same status and has a *Re-check* button (no restart needed after installing).

| Distribution | Command |
|---|---|
| Ubuntu, Debian, Linux Mint | `sudo apt install gstreamer1.0-libav gstreamer1.0-plugins-ugly` |
| Fedora | `sudo dnf install https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-$(rpm -E %fedora).noarch.rpm && sudo dnf swap ffmpeg-free ffmpeg --allowerasing && sudo dnf install gstreamer1-plugin-libav gstreamer1-plugins-ugly` |
| Arch, Manjaro, EndeavourOS | `sudo pacman -S gst-libav gst-plugins-ugly` |
| openSUSE | `sudo zypper install opi && opi codecs` (Packman) |

Fedora's own `ffmpeg-free` has no H.264/H.265, so `gstreamer1-plugin-libav`
alone only gives AAC; the full FFmpeg comes from RPM Fusion. OpenH264
(`gstreamer1-plugin-openh264`, Cisco's repository) gives software H.264 decode
too.

A host plugin built for a *newer* GStreamer than the bundled 1.28 cannot be
loaded (GStreamer refuses it); the codec check reports it as "installed but
incompatible" - a newer AppImage is needed then. `GCS_NO_HOST_CODECS=1`
starts the AppImage with its bundled plugins only.

**Built from source.** The app uses whatever the GStreamer it runs against
provides: `scripts/build-gstreamer.sh --enable-patented` builds the codecs into
`./gstreamer/install`; a build against the system GStreamer uses the
distribution packages above.

## Tests

UI end-to-end tests drive the real app through AT-SPI and an opt-in local test
API; see [tests/README.md](tests/README.md).

## License

GPU Cine Studio is free software, licensed under the GNU General Public
License, version 3 or (at your option) any later version
(**GPL-3.0-or-later**); see [LICENSE](LICENSE).

The signs in `src/fonts` come from the Noto fonts (SIL Open Font License 1.1, see
[src/fonts/OFL.txt](src/fonts/OFL.txt)).

Copyright (C) 2025-2026 hygy

The app runs on a patched GStreamer Editing Services library, which is
licensed under the LGPL-2.1-or-later like the rest of GStreamer; the patch is
in [patches/](patches/).
