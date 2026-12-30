#!/usr/bin/env python3
"""Makes what the cards of the Transition tab show:

  src/images/transitions/from.png, to.png    two drawn pictures
  src/images/transitions/<type>.png          the mask of each wipe, 0..255, drawn by the very code
                                             the wipes use (src/core/gl/wipemask)
  src/shaders/transition.frag.qsb            the compiled shader

Run it after adding a type to TimelinePanel.qml's availableTransitionTypes, and add its
picture to src/resources.qrc.

  scripts/make-transition-pictures.py     needs python3-pil, python3-numpy, gcc, the GStreamer
                                          headers, qt6-shader-baker
"""
import ctypes
import importlib.util
import math
import os
import re
import shutil
import subprocess
import tempfile

import numpy as np
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "src", "images", "transitions")
_spec = importlib.util.spec_from_file_location("pictures", os.path.join(ROOT, "scripts", "make-effect-pictures.py"))
D = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(D)
W, H, DEPTH = D.W, D.H, 16
# GESVideoStandardTransitionType, the number smptealpha and gccwipe get as "type"
NUMBER = {"bar-wipe-lr": 1, "bar-wipe-tb": 2, "box-wipe-br": 5, "box-wipe-bl": 6, "box-wipe-rc": 24, "iris-rect": 101,
          "four-box-wipe-ci": 7, "barndoor-v": 21, "barndoor-h": 22, "barndoor-dbl": 45, "barndoor-dtl": 46,
          "diagonal-tl": 41, "diagonal-tr": 42, "barnvee-u": 67, "clock-cw12": 201}


def evening():
    """the second picture: the sea at sunset, with a boat"""
    y = np.linspace(0, 1, H)[:, None, None]
    sky = np.array([92, 44, 96]) * (1 - y) + np.array([255, 168, 84]) * y
    im = Image.fromarray(np.broadcast_to(sky, (H, W, 3)).astype(np.uint8)).convert("RGBA")
    top, d = D.big()
    d.ellipse(D.pts((110, 42), (146, 78)), fill=(255, 226, 150))
    d.rectangle(D.pts((-1, 66), (W + 1, H + 1)), fill=(70, 40, 84))
    for i in range(7):
        w = 21 - i * 2 + 3 * math.sin(i * 2)
        d.rectangle(D.pts((128 - w, 69 + i * 5.5), (128 + w, 71 + i * 5.5)), fill=(240, 160, 100))
    d.polygon(D.pts((38, 78), (78, 78), (71, 88), (45, 88)), fill=(34, 22, 40))
    d.polygon(D.pts((57, 26), (57, 74), (80, 74)), fill=(250, 236, 220))
    d.polygon(D.pts((54, 34), (54, 74), (39, 74)), fill=(232, 206, 196))
    im.alpha_composite(D.small(top))
    return im.convert("RGB")


C_CODE = """
#include "gstmask.h"
int draw (int type, int depth, int w, int h, guint32 *out)
{
  const GList *l;
  gcc_wipemask_init ();
  for (l = gcc_wipemask_get_definitions (); l; l = l->next) {
    const GstMaskDefinition *def = l->data;
    if (def->type == type) {
      GstMask m = { type, out, def->user_data, w, h, depth, NULL };
      def->draw_func (&m);
      return 1;
    }
  }
  return 0;
}
"""


def masks():
    src = os.path.join(ROOT, "src", "core", "gl", "wipemask")
    flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", "gstreamer-1.0"], text=True).split()
    with tempfile.TemporaryDirectory() as d:
        c, so = os.path.join(d, "draw.c"), os.path.join(d, "draw.so")
        open(c, "w").write(C_CODE)
        subprocess.run(["gcc", "-shared", "-fPIC", "-O1", "-w", "-I" + src, c, *(os.path.join(src, f) for f in ("gstmask.c", "paint.c", "barboxwipes.c")),
                        "-o", so, *flags, "-lm"], check=True)
        lib = ctypes.CDLL(so)
        for nick, number in NUMBER.items():
            m = np.full((H, W), 0xffffffff, np.uint32)
            assert lib.draw(number, DEPTH, W, H, m.ctypes.data_as(ctypes.c_void_p)), nick
            # what the code leaves undrawn (a last row or column): as gst_gl_wipe_build_mask()
            drawn = m != 0xffffffff
            for y, x in zip(*np.nonzero(~drawn)):
                m[y, x] = m[y, x - 1] if x and drawn[y, x - 1] else m[y - 1, x] if y else 0
            yield nick, Image.fromarray((np.clip(m.astype(float) / (1 << DEPTH), 0, 1) * 255 + 0.5).astype(np.uint8))


def main():
    panel = open(os.path.join(ROOT, "src", "ui", "editing", "TimelinePanel.qml"), encoding="utf-8").read()
    nicks = re.findall(r'nick: "([^"]+)"', panel[panel.index("property var availableTransitionTypes"):])
    assert set(nicks) == set(NUMBER) | {"crossfade"}, "the types of the program have changed"
    os.makedirs(OUT, exist_ok=True)
    D.scene().save(os.path.join(OUT, "from.png"), optimize=True)
    evening().save(os.path.join(OUT, "to.png"), optimize=True)
    for nick, mask in masks():
        mask.save(os.path.join(OUT, nick + ".png"), optimize=True)
    qsb = shutil.which("qsb") or "/usr/lib/qt6/bin/qsb"
    frag = os.path.join(ROOT, "src", "shaders", "transition.frag")
    subprocess.run([qsb, "--glsl", "100 es,120,150", "-o", frag + ".qsb", frag], check=True)


if __name__ == "__main__":
    main()
