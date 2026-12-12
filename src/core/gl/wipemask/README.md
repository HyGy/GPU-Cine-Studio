# wipemask: SMPTE transition masks (copied from GStreamer)

`gstmask.c`, `gstmask.h`, `barboxwipes.c`, `paint.c` and `paint.h` are copied
from GStreamer 1.28.8, `subprojects/gst-plugins-good/gst/smpte/` (the code
behind `smptealpha`/`smpte`). Licence: LGPL-2.1-or-later header as in the
originals (the files say "version 2 or later" of the Library GPL), which is
compatible with this project's GPL-3.

They are the single source of truth for the 64 wipe shapes, so the GPU
`gccwipe` element (`../gstglwipe.c`) draws exactly the masks `smptealpha`
draws. Do not edit them. The only change against upstream is one added
`#include "wipemask_ns.h"` line in `gstmask.h` and `paint.h`; that header
renames the external symbols (`gst_mask_*` -> `gcc_wipemask_*`, ...) so they
cannot clash with libgstsmpte.so. To check:

    for f in gstmask.c gstmask.h barboxwipes.c paint.c paint.h; do
      diff <(cat gstreamer/src/subprojects/gst-plugins-good/gst/smpte/$f) \
           src/core/gl/wipemask/$f; done

`gcc_wipemask_init()` must be called once before use (upstream does it from the
plugin's class_init); it is idempotent via g_once.
