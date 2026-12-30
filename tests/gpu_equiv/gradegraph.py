#!/usr/bin/env python3
"""gccgradegraph (GPU, src/core/gl/gstglgradegraph.c) vs gcsgradegraph (CPU
twin, src/core/cpu/gstcsgradegraph.c) on a set of grade graphs, and the
backward-compatibility check against the old per-node elements.
Build first: tests/gpu_equiv/build.sh

    tests/gpu_equiv/gradegraph.py [BACKEND] [graphs|fx|matte|keys|compat|defaults|direction|all]
      BACKEND: gpu (default) | gpu-gles | gpu-nvidia | gpu-mesa | llvmpipe

graphs: one equiv run, every graph a --point "graph=<json>"; bar on A-B
  (CPU vs GPU): RGB max <= 2 of 255, alpha identical. Invalid graphs (cycle,
  second link into a port, ...) and passthrough graphs are --neutral points:
  both elements must return the input unchanged (A-B and B-N identical).
compat: a links-less (serial) grade through the graph elements vs the old
  chain of gccgrade / gcsgrade / gcclut3d elements, one element per node (what
  ClipEffects built before the graph): new GL vs old GL, new CPU vs old CPU,
  bar max <= 1 of 255 for the LUT chains, <= 2 (mean <= 0.25) for chains of
  steep correctors - see compat_chains() for why it is not 0.
defaults: the Resolve-style corrector params (hue, lum-mix, color-boost,
  shadows, highlights) written explicitly at their defaults (lum-mix 100)
  into every corrector of every graph must give byte-identical output (CPU
  path A, GPU path B, no-GL path R) to the same graph without them. With
  GG_BASE_EQUIV_OUT=<dir of an equiv binary built from the commit before
  these params> the old build must also be byte-identical to the new one
  for (1) the graphs without the new keys and without per-channel
  adjustments, (2) every graph with lum-mix 0 written into its correctors
  (lum-mix 0 = the old maths; with per-channel adjustments and lum-mix at its
  default 100 a grade looks different from before - intended).
  Inputs: two random patterns; GG_DEFAULTS_CUBE=1 adds the 4096x4096 cube
  (every 24-bit RGB value, ~25 GB of temporary dumps).
direction: every new param moves the picture the documented way, measured
  on the GPU (B) and the CPU (R) output of a random pattern: hue rotates the
  Rec.709 CbCr angle by the given degrees with the luma kept, lum-mix keeps
  the luma under a per-channel gain, color-boost raises the chroma of
  low-chroma pixels much more than that of high-chroma ones (when negative:
  lowers that of high-chroma ones much more than that of low-chroma ones),
  shadows / highlights move the luma of dark / bright pixels only.
"""
import json
import math
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
RUN = os.environ.get("GG_RUN", os.path.join(HERE, "run.sh"))


def write_cube(path, n=17):
    lines = ["TITLE \"gradegraph test\"", f"LUT_3D_SIZE {n}"]
    for b in range(n):
        for g in range(n):
            for r in range(n):
                x = [r / (n - 1), g / (n - 1), b / (n - 1)]
                l = 0.2126 * x[0] + 0.7152 * x[1] + 0.0722 * x[2]
                y = [min(1.0, 0.03 + x[0] * 1.1 - 0.1 * x[2] * x[1]),
                     (x[1] ** 1.15) * 0.97 + 0.02 * l,
                     max(0.0, x[2] * 0.8 + 0.12 * (1 - l))]
                lines.append(" ".join(f"{v:.6f}" for v in y))
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")


C1 = {"lift-master": 0.05, "gain-r": 1.2, "saturation": 1.3, "contrast": 1.2}
C2 = {"gamma-master": -0.3, "offset-b": 0.04, "temperature": -0.5,
      "curve-points": "m:0,0;0.25,0.2;0.75,0.82;1,1|b:0,0.03;1,0.95"}
C3 = {"saturation": 0.2, "gain-master": 0.8, "tint": 0.4}
C4 = {"lift-b": 0.1, "gamma-r": 0.3, "contrast": 0.7, "pivot": 0.3}
C5 = {"temperature": 0.9, "saturation": 1.8}
C6 = {"offset-master": -0.05, "gain-g": 1.4}
C7 = {"curve-points": "m:0,0.1;0.5,0.4;1,0.9|r:0,0;0.6,0.7;1,1"}
CS = [C1, C2, C3, C4, C5, C6, C7]
# Resolve-style adjustment controls (gstgradecommon.h steps 7-9, 11)
NEW_DEFAULTS = {"mid-detail": 0, "hue": 0, "lum-mix": 100, "color-boost": 0, "shadows": 0, "highlights": 0}
for _c in ("master", "r", "g", "b"):
    NEW_DEFAULTS["curve-intensity-" + _c] = 100
for _w in ("shadow", "midtone", "highlight"):
    for _c in ("master", "r", "g", "b"):
        NEW_DEFAULTS[f"log-{_w}-{_c}"] = 0
NEW_DEFAULTS.update({"log-low-range": 0.333, "log-high-range": 0.55, "lift-y": 0, "gamma-y": 0, "gain-y": 1})
for _c in "rgb":
    NEW_DEFAULTS.update({"clip-low-" + _c: 50, "clip-high-" + _c: 50, "clip-low-soft-" + _c: 0, "clip-high-soft-" + _c: 0})
for _o in "rgb":
    NEW_DEFAULTS.update({f"mix-{_o}-{_i}": int(_o == _i) for _i in "rgb"})
NEW_DEFAULTS.update({"mix-lum": 1, "mix-mono": 0, "mono-r": 0.2126, "mono-g": 0.7152, "mono-b": 0.0722})
# a corrector param that makes lum-mix (default 100) do something
PER_CHANNEL = ("lift-r", "lift-g", "lift-b", "gamma-r", "gamma-g", "gamma-b", "gain-r", "gain-g",
               "gain-b", "offset-r", "offset-g", "offset-b", "temperature", "tint")
P1 = {"hue": 35, "saturation": 1.2}
P2 = {"lum-mix": 100, "gain-r": 1.4, "lift-b": 0.05, "temperature": 0.4}
P3 = {"color-boost": 70, "shadows": 40, "highlights": -60}
P4 = {"color-boost": -80, "hue": -150, "lum-mix": 40, "gamma-g": 0.3,
      "curve-points": "m:0,0;0.3,0.25;1,1"}
# curve intensity + soft clip (gstgradecommon.h steps 12, 13)
P5 = {"gain-master": 1.7, "clip-high-soft-r": 60, "clip-high-soft-g": 60, "clip-high-soft-b": 60, "clip-low-g": 65,
      "clip-high-b": 25, "clip-low-soft-r": 40}
P6 = {"contrast": 1.8, "curve-intensity-master": 50, "curve-intensity-b": 0, "clip-high-soft-g": 80,
      "curve-points": "m:0,0.1;0.5,0.7;1,0.9|b:0,1;1,0"}
# the luma-only curve (section "y:", step 12), alone and with everything around it
P7 = {"curve-points": "y:0,0;0.3,0.5;1,1"}
P8 = {"gain-master": 1.5, "gain-r": 1.2, "curve-intensity-master": 70, "clip-high-soft-r": 60, "clip-low-g": 60,
      "curve-points": "m:0,0;0.4,0.3;1,1|r:0,0.05;1,0.9|y:0,0.1;0.5,0.4;1,0.85"}
# Mid/Detail (gstgradegraphcommon.h): three extra passes into a small grid
P9 = {"mid-detail": 100}
P10 = {"mid-detail": -100}
P11 = {"mid-detail": 60, "gain-r": 1.3, "contrast": 1.2, "curve-points": "m:0,0;0.3,0.25;1,1"}
# the Log wheels (gstgradecommon.h step 7b)
P12 = {"log-shadow-master": 0.2, "log-midtone-r": -0.4, "log-highlight-b": 0.3, "log-highlight-g": -0.6}
P13 = {"log-shadow-r": 1.5, "log-shadow-b": -0.5, "log-midtone-master": 0.8, "log-low-range": 0.5, "log-high-range": 0.4,
       "gain-r": 1.3, "hue": 20, "shadows": 30, "clip-high-soft-g": 40}
# Resolve's Y values, and lum-mix on the r / g / b curves and the Offset wheel
P14 = {"lift-y": 0.1, "gamma-y": 0.3, "gain-y": 1.3, "gain-r": 1.2, "offset-b": 0.1}
P15 = {"lum-mix": 60, "gain-y": 0.8, "clip-high-soft-g": 40,
       "curve-points": "m:0,0;0.4,0.5;1,0.95|r:0,0.1;0.5,0.3;1,1|b:0,0;0.5,0.8;1,0.9|y:0,0.05;0.5,0.6;1,1"}
# the RGB mixer (step 11b)
P16 = {"mix-r-g": 0.4, "mix-g-g": 0.7, "mix-b-r": -0.3, "gain-r": 1.2, "curve-points": "m:0,0;0.4,0.5;1,1"}
P17 = {"mix-mono": 1, "mono-r": 0.7, "mono-b": -0.2, "contrast": 1.2, "saturation": 1.3}
PS = [P1, P2, P3, P4, P5, P6, P7, P8, P9, P10, P11, P12, P13, P14, P15, P16, P17]
MODES = ["normal", "add", "subtract", "multiply", "screen", "overlay", "softlight",
         "hardlight", "difference", "lighten", "darken", "color", "luminosity"]


def corr(nid, p, enabled=True):
    return {"id": nid, "type": "corrector", "enabled": enabled, "params": p}


def lut(nid, path, intensity=1.0, enabled=True):
    return {"id": nid, "type": "lut3d", "enabled": enabled,
            "params": {"lut-file": path, "intensity": intensity}}


def L(a, b, port=0):
    return {"from": a, "to": b, "port": port}


def branches(k, mixer, params=None, enabled=True):
    """src -> n1..nk (one corrector each) -> mixer m1 ports 0..k-1 -> out."""
    nodes = [corr(f"n{i + 1}", CS[i % len(CS)]) for i in range(k)]
    nodes.append({"id": "m1", "type": mixer, "enabled": enabled, "params": params or {}})
    links = [L("src", f"n{i + 1}") for i in range(k)] + \
            [L(f"n{i + 1}", "m1", i) for i in range(k)] + [L("m1", "out")]
    return {"nodes": nodes, "links": links}


def graphs(cube):
    g = []   # (name, graph, neutral)
    g.append(("serial (no links)", {"nodes": [corr("n1", C1), corr("n2", C2), lut("n3", cube, 0.8)]}, False))
    g.append(("serial (links)", {"nodes": [corr("n1", C1), corr("n2", C2), lut("n3", cube, 0.8)],
                                 "links": [L("src", "n1"), L("n1", "n2"), L("n2", "n3"), L("n3", "out")]}, False))
    g.append(("parallel 2", branches(2, "parallel"), False))
    g.append(("parallel 3", branches(3, "parallel"), False))
    g.append(("parallel 8 (chunked)", branches(8, "parallel"), False))
    for m in MODES:
        g.append((f"layer {m} 0.5", branches(2, "layer", {"mode": m, "opacity": 0.5}), False))
        g.append((f"composite {m}", {"nodes": [corr("n1", dict(C1, **{"composite-mode": m})), corr("n2", C2)]}, False))
        # with the node's LUT: the mode comes after it (ClipEffects::gradeGraphJson writes this pair)
        n = lut("n1~lut", cube, 0.8)
        n["params"]["composite-of"] = "n1"
        g.append((f"composite {m} + LUT", {"nodes": [corr("n1", dict(C1, **{"composite-mode": m})), n]}, False))
    g.append(("composite overlay, neutral node", {"nodes": [corr("n1", {"composite-mode": "overlay"})]}, False))
    g.append(("passthrough: composite normal", {"nodes": [corr("n1", {"composite-mode": "normal"})]}, True))
    g.append(("layer screen 1.0 x3", branches(3, "layer", {"mode": "screen", "opacity": 1.0}), False))
    g.append(("layer softlight 0.7 x8 (chunked)", branches(8, "layer", {"mode": "softlight", "opacity": 0.7}), False))
    lb = branches(2, "parallel")
    lb["nodes"][1] = lut("n2", cube, 1.0)
    g.append(("LUT in a branch", lb, False))
    lb2 = branches(3, "layer", {"mode": "overlay", "opacity": 0.6})
    lb2["nodes"].append(corr("n9", C5))      # serial after the mixer
    lb2["nodes"][2] = lut("n3", cube, 0.5)
    lb2["links"] = [l for l in lb2["links"] if l["to"] != "out"] + [L("m1", "n9"), L("n9", "out")]
    g.append(("LUT branch + layer + serial after", lb2, False))
    d = branches(2, "parallel")
    d["nodes"].append(corr("n9", {"saturation": 0.0, "gain-master": 0.2}))   # dangling
    d["links"].append(L("n1", "n9"))
    g.append(("dangling node", d, False))
    dis = branches(2, "parallel")
    dis["nodes"][0]["enabled"] = False
    g.append(("disabled node", dis, False))
    g.append(("disabled mixer (-> input 0)", branches(3, "layer", {"mode": "difference", "opacity": 1.0}, enabled=False), False))
    gap = branches(3, "parallel")
    gap["links"] = [l for l in gap["links"] if not (l["to"] == "m1" and l["port"] == 1)]
    g.append(("mixer with an empty port", gap, False))
    nested = {"nodes": [corr("n1", C1), corr("n2", C3), corr("n3", C4),
                        {"id": "m1", "type": "parallel", "params": {}},
                        {"id": "m2", "type": "layer", "params": {"mode": "multiply", "opacity": 0.8}}],
              "links": [L("src", "n1"), L("n1", "n2"), L("n1", "n3"), L("n2", "m1", 0), L("n3", "m1", 1),
                        L("src", "m2", 0), L("m1", "m2", 1), L("m2", "out")]}
    g.append(("nested: parallel into layer over src", nested, False))
    # Splitter / Combiner: the "channel" nodes are what ClipEffects::gradeGraphJson () makes of a splitter's outputs
    def split(correctors, ports=(0, 1, 2), on=True):
        ch = [{"id": f"s~{c}", "type": "channel", "enabled": on, "params": {"channel": i}} for i, c in enumerate("rgb")]
        return {"nodes": [{"id": "s", "type": "splitter", "params": {}}] + ch + correctors + [{"id": "c", "type": "combiner", "params": {}}],
                "links": [L("src", "s")] + [L("s", n["id"]) for n in ch] + [L("s~" + "rgb"[i], n["id"]) for i, n in enumerate(correctors)]
                + [L(n["id"], "c", ports[i]) for i, n in enumerate(correctors)] + [L("c", "out")]}
    g.append(("splitter, combiner: nothing changed", split([corr("n1", {}), corr("n2", {}), corr("n3", {})]), True))
    g.append(("splitter, a corrector per channel, combiner", split([corr("n1", {"gain-master": 1.3}), corr("n2", C2), corr("n3", {"gamma-master": 0.4})]), False))
    g.append(("combiner with one input (the others are black)", split([corr("n1", {})], (1,)), False))
    g.append(("splitter off", split([corr("n1", {}), corr("n2", C1), corr("n3", {})], on=False), False))
    g.append(("invalid: port 3 of a combiner", split([corr("n1", C1), corr("n2", C1), corr("n3", C1)], (0, 1, 3)), True))
    for i, p in enumerate(PS):
        g.append((f"primaries P{i + 1}", {"nodes": [corr("n1", p)]}, False))
    g.append(("primaries in branches + layer", {
        "nodes": [corr("n1", P1), corr("n2", P3), corr("n3", P2),
                  {"id": "m1", "type": "layer", "params": {"mode": "overlay", "opacity": 0.6}}],
        "links": [L("src", "n1"), L("src", "n2"), L("n1", "n3"), L("n3", "m1", 0), L("n2", "m1", 1),
                  L("m1", "out")]}, False))
    # passthrough / invalid: must equal the input
    cyc = {"nodes": [corr("n1", C1), corr("n2", C2), {"id": "m1", "type": "parallel", "params": {}}],
           "links": [L("src", "m1", 0), L("n2", "m1", 1), L("m1", "n1"), L("n1", "n2"), L("n2", "out")]}
    g.append(("invalid: cycle", cyc, True))
    cyc2 = branches(2, "parallel")
    cyc2["nodes"].append(corr("n8", C1))
    cyc2["nodes"].append(corr("n9", C1))
    cyc2["links"] += [L("n8", "n9"), L("n9", "n8")]
    g.append(("invalid: cycle among dangling nodes", cyc2, True))
    dup = branches(2, "parallel")
    dup["links"].append(L("src", "m1", 1))
    g.append(("invalid: two links into one port", dup, True))
    bad = {"nodes": [corr("n1", C1)], "links": [L("src", "n1", 1), L("n1", "out")]}
    g.append(("invalid: port 1 of a corrector", bad, True))
    g.append(("invalid: unknown link end", {"nodes": [corr("n1", C1)], "links": [L("src", "nx"), L("n1", "out")]}, True))
    g.append(("passthrough: src -> out, nodes dangling",
              {"nodes": [corr("n1", C1)], "links": [L("src", "out"), L("src", "n1")]}, True))
    g.append(("passthrough: out unconnected", {"nodes": [corr("n1", C1)], "links": [L("src", "n1")]}, True))
    g.append(("passthrough: neutral nodes", {"nodes": [corr("n1", {}), lut("n2", cube, 0.0)]}, True))
    g.append(("passthrough: no nodes", {"nodes": []}, True))
    g.append(("passthrough: new params at defaults", {"nodes": [corr("n1", dict(NEW_DEFAULTS))]}, True))
    g.append(("passthrough: lum-mix without per-channel adjustments",
              {"nodes": [corr("n1", {"lum-mix": 100})]}, True))
    g.append(("passthrough: lum-mix 0", {"nodes": [corr("n1", {"lum-mix": 0})]}, True))
    return g


def win(t, **kw):
    w = {"type": t, "on": True, "invert": False, "size": 50, "aspect": 50, "pan": 50, "tilt": 50,
         "rotate": 0, "opacity": 100, "soft1": 5}
    w.update(kw)
    return w


SQUARE = [[-0.5, -0.5], [0.5, -0.5], [0.5, 0.5], [-0.5, 0.5]]
STAR = [[0, -0.5], [0.15, -0.1], [0.5, -0.05], [0.2, 0.15], [0.3, 0.5], [0, 0.28], [-0.3, 0.5],
        [-0.2, 0.15], [-0.5, -0.05], [-0.15, -0.1]]


def qual(mode="hsl", invert=False, black=0, white=100, **rows):
    q = {"mode": mode, "invert": invert, "finesse": {"blackClip": black, "whiteClip": white}}
    for k, v in rows.items():
        q[k] = dict(v, on=True)
    return q


def node_lut(path, intensity=1.0, nid="n1"):
    """The LUT of corrector `nid`, as ClipEffects::gradeGraphJson writes it."""
    n = lut(nid + "~lut", path, intensity)
    n["params"]["composite-of"] = nid
    return n


def q3(strokes, **d):
    """The 3D qualifier (gstgradeq3.h): strokes = [(colours, subtracts), ...]."""
    return qual("3d", d3=dict(d, strokes=[{"colors": c, "sub": s} for c, s in strokes]))


SKIN, SKY, GREY = [[0.8, 0.55, 0.42], [0.6, 0.4, 0.3]], [[0.2, 0.4, 0.8]], [[0.5, 0.5, 0.5]]


def matte_graphs(cube=None):
    """(name, graph): corrector mattes (qualifier x windows), GPU vs CPU."""
    G = dict(C1, **{"gain-master": 1.6, "saturation": 0.3})
    m = []
    def one(name, **p):
        m.append((name, {"nodes": [corr("n1", dict(G, **p))]}))
    one("qualifier hue+sat+lum soft", qualifier=qual(hue={"center": 30, "width": 20, "soft": 8},
        sat={"low": 20, "high": 90, "lsoft": 10, "hsoft": 5}, lum={"low": 15, "high": 85, "lsoft": 6, "hsoft": 6}))
    one("qualifier hue wraps 0/100", qualifier=qual(hue={"center": 96, "width": 18, "soft": 5}))
    one("qualifier hard edges, inverted", qualifier=qual(invert=True, lum={"low": 40, "high": 60}))
    one("qualifier rgb", qualifier=qual("rgb", red={"low": 30, "high": 100, "lsoft": 10, "hsoft": 0},
        blue={"low": 0, "high": 50, "lsoft": 0, "hsoft": 15}))
    one("qualifier lum mode + clip", qualifier=qual("lum", black=20, white=70, lum={"low": 30, "high": 70, "lsoft": 20, "hsoft": 20}))
    one("3d flat", qualifier=q3([(SKIN, False)]))
    one("3d soft, no adaptive softness", qualifier=q3([(SKIN, False), (SKY, False)], kind="soft", soft=50, adaptive=False))
    one("3d hard tight, inverted", qualifier=dict(q3([(SKIN + SKY, False)], kind="tight", tol=60, low=80, high=80), invert=True))
    one("3d luma", qualifier=q3([(GREY, False)], kind="luma", low=10, high=15, lsoft=20, hsoft=10))
    one("3d with a subtracted colour, moved and turned", qualifier=q3([(SKIN, False), (SKY, False), (GREY, True)], tol=35, soft=30,
        x=5, y=-8, angle=20))
    one("3d, 128 colours", qualifier=q3([([[i / 127, 0.3, 1 - i / 127] for i in range(128)], False)], tol=8, soft=10))
    one("3d x window", qualifier=q3([(SKY, False)], tol=40), windows=[win("circle", size=70, soft1=15)])
    one("window linear soft rotated", windows=[win("linear", size=40, aspect=70, pan=40, tilt=60, rotate=25, soft1=8)])
    one("window linear, four softnesses", windows=[win("linear", size=40, aspect=60, rotate=20, soft1=30, soft2=0, soft3=12, soft4=4,
        softSides=True)])
    one("window polygon, inside + outside", windows=[win("polygon", size=70, rotate=10, points=STAR, inside=8, outside=15, softSides=True)])
    one("window curve, inside only", windows=[win("curve", size=60, points=STAR, inside=10, outside=0, softSides=True)])
    one("qualifier hue, sym -60", qualifier=qual(hue={"center": 5, "width": 20, "soft": 15, "sym": -60}))
    one("qualifier hue, sym 100", qualifier=qual(hue={"center": 60, "width": 20, "soft": 15, "sym": 100}))
    one("window circle inverted, opacity", windows=[win("circle", size=60, aspect=35, invert=True, opacity=70, soft1=12)])
    one("window gradient", windows=[win("gradient", rotate=-30, soft1=20, pan=55, tilt=45)])
    one("window polygon star", windows=[win("polygon", size=70, rotate=10, soft1=6, points=STAR)])
    one("window with a track", windows=[dict(win("circle", size=40, aspect=60, pan=30, tilt=60, soft1=8), track={"x": 12, "y": -9, "s": 1.6, "r": 25})])
    one("window curve", windows=[win("curve", size=60, aspect=60, soft1=10, points=STAR)])
    one("windows union of three", windows=[win("circle", pan=25, size=30, soft1=6), win("linear", pan=75, size=30, soft1=4),
        win("polygon", tilt=80, size=40, points=SQUARE, soft1=3)])
    one("qualifier x window", qualifier=qual(sat={"low": 25, "high": 100, "lsoft": 15, "hsoft": 0}),
        windows=[win("circle", size=70, soft1=15)])
    one("Mid/Detail inside a window", **{"mid-detail": 80}, windows=[win("circle", size=50, soft1=10)])
    one("window off -> no matte", windows=[dict(win("circle", size=20), on=False)])
    one("composite overlay inside a soft window", **{"composite-mode": "overlay"}, windows=[win("circle", size=55, soft1=12)])
    sub = {"nodes": [corr("n1", C2), corr("n2", dict(G, windows=[win("circle", size=45, soft1=10)])),
                     corr("n3", dict(C5, qualifier=qual(lum={"low": 50, "high": 100, "lsoft": 20, "hsoft": 0})))]}
    m.append(("serial: matte nodes between plain ones", sub))
    par = branches(2, "layer", {"mode": "normal", "opacity": 1.0})
    par["nodes"][1]["params"] = dict(par["nodes"][1]["params"], windows=[win("polygon", points=SQUARE, rotate=30, soft1=5)])
    m.append(("layer over a windowed branch", par))
    if cube:
        import maskfile as M
        pic, d = (1920, 1080), os.path.dirname(cube)
        near = M.write(os.path.join(d, "near.gcsmask"), pic, [(0, (500, 100, 700, 700), 200, 200, M.disc(200), True)])
        edge = M.write(os.path.join(d, "edge.gcsmask"), pic, [(-40000, (0, 0, 9, 9), 1, 1, b"\xff", True), (0, (-300, -200, 1000, 1000), 150, 150, M.disc(150, 0.4, 0.4), True)])
        gone = M.write(os.path.join(d, "gone.gcsmask"), pic, [(0, (500, 100, 700, 700), 4, 4, bytes(16), False)])
        late = M.write(os.path.join(d, "late.gcsmask"), pic, [(9000000, (0, 0, 1920, 1080), 1, 1, b"\xff", True)])
        def obj(name, files, **p):
            one("object mask: " + name, objectMask=dict({"layers": files}, **{k: p.pop(k) for k in ("grow", "soft", "invert") if k in p}), **p)
        obj("plain", [near])
        obj("inverted", [near], invert=True)
        obj("grown, over the picture's edge", [edge], grow=25)
        obj("shrunk and soft, over the picture's edge", [edge], grow=-20, soft=40)
        obj("soft", [near], soft=100)
        obj("a later layer counts, one for another time does not", [edge, near, late])
        obj("the object is not seen -> nothing", [near, gone])
        obj("not seen, inverted -> all", [near, gone], invert=True)
        obj("no mask at this time -> nothing", [late], invert=True)
        obj("no file -> nothing", [os.path.join(d, "none.gcsmask"), cube], invert=True)
        obj("x window x qualifier", [near], windows=[win("circle", size=45, soft1=10)], qualifier=qual(lum={"low": 20, "high": 100, "lsoft": 20, "hsoft": 0}))
        obj("with the node's key gain and composite mode", [near], soft=10, key={"outGain": 0.5}, **{"composite-mode": "overlay"})
        m.append(("object mask: node LUT, two masks in one grade", {"nodes": [corr("n1", dict(G, objectMask={"layers": [near]})), node_lut(cube, 0.8),
                                                                                    corr("n2", dict(C2, objectMask={"layers": [edge], "soft": 20}))]}))
        w = [win("circle", size=55, soft1=12)]
        lumq = qual(lum={"low": 40, "high": 100, "lsoft": 20, "hsoft": 0})
        m.append(("node LUT in a soft window", {"nodes": [corr("n1", dict(G, windows=w)), node_lut(cube, 0.8), corr("n2", C2)]}))
        m.append(("LUT only, qualifier x window", {"nodes": [corr("n1", {"qualifier": lumq, "windows": w}), node_lut(cube)]}))
    return m


def fin(q, **f):
    return dict(q, finesse=dict(q["finesse"], **f))


def key_graphs(cube=None):
    """(name, graph): Matte Finesse, Key palette values and key links."""
    G = dict(C1, **{"gain-master": 1.6, "saturation": 0.3})
    # with a saturation range: the hue of a grey pixel is only rounding noise (it flips on GLES)
    Q = qual(hue={"center": 30, "width": 40, "soft": 12}, sat={"low": 15, "high": 100, "lsoft": 8, "hsoft": 0}, lum={"low": 20, "high": 80, "lsoft": 15, "hsoft": 15})
    W = [win("circle", size=70, soft1=12)]
    m = []

    def one(name, key=None, windows=None, **f):
        p = dict(G, qualifier=fin(Q, **f))
        if key: p["key"] = key
        if windows: p["windows"] = windows
        m.append(("key: " + name, {"nodes": [corr("n1", p)]}))
    one("pre-filter", preFilter=60)
    m.append(("key: 3d with finesse", {"nodes": [corr("n1", dict(G, windows=W, qualifier=fin(q3([(SKIN, False)], tol=30), denoise=40, blurRadius=10)))]}))
    one("denoise 1 median", denoise=20)
    one("denoise 4 medians", denoise=100)
    one("clean black", cleanBlack=70)
    one("clean white", cleanWhite=70)
    for i, k in enumerate(("shrink", "grow", "open", "close")):
        one("morph " + k, morph=k, radius=(8, 20, 60, 100)[i], iterations=i + 1)
    one("blur small", blurRadius=4)
    one("blur middle", blurRadius=30)
    one("blur large", blurRadius=100)
    one("blur + ratio in", blurRadius=20, inOutRatio=-60)
    one("blur + ratio out", blurRadius=20, inOutRatio=80)
    one("tones", shadow=20, midtone=100, highlight=50)
    one("post-filter", blurRadius=10, postFilter=100)
    one("everything", preFilter=30, denoise=60, cleanBlack=40, cleanWhite=40, blackClip=10, whiteClip=90, morph="close",
        radius=10, blurRadius=8, inOutRatio=20, midtone=80, postFilter=50, windows=W)
    one("qualifier gain, offset", {"qualGain": 0.6, "qualOffset": 0.2}, W)
    one("qualifier + window (mask)", {"qualMask": True}, W)
    one("output gain, offset", {"outGain": 0.5, "outOffset": 0.1})
    m.append(("key: node strength without a matte", {"nodes": [corr("n1", dict(G, key={"outGain": 0.4}))]}))

    def linked(name, key=None, own=None, mixers=None, links=None, n=2):
        nodes = [corr(f"n{i}", {"qualifier": Q} if i % 2 else {"windows": W}) for i in range(1, n)]
        nodes.append(corr(f"n{n}", dict(G, key=key or {}, **(own or {}))))
        m.append(("key: " + name, {"nodes": nodes, "keyMixers": mixers or [],
                                   "keyLinks": links or [{"from": "n1", "to": "n2", "port": 0}]}))
    linked("key input")
    A = {"from": "n1", "to": "out", "port": 0}
    m.append(("key: alpha output", {"nodes": [corr("n1", dict(G, windows=W))], "keyLinks": [A]}))
    m.append(("key: alpha output of a node that changes nothing, then a glow", {"nodes": [corr("n1", {"windows": W}), corr("n2", {"fx": [FX("glow")]})], "keyLinks": [A]}))
    m.append(("key: alpha output, everything selected", {"nodes": [corr("n1", G)], "keyLinks": [A]}))
    linked("key input inverted, gain, blur", {"inInvert": True, "inGain": 1.4, "inOffset": -0.1, "inBlurR": 20, "inBlurHV": 60})
    linked("key input x own window (matte)", own={"windows": W})
    linked("key input + own window (mask)", {"inMask": True}, {"windows": W})
    six = [{"from": f"n{i}", "to": "k", "port": i - 1} for i in range(1, 8)] + [{"from": "k", "to": "n8"}]
    linked("key mixer, two chained ops", mixers=[{"id": "k", "params": {"inputs": [
        {}, {"mode": "subtract"}, {"mode": "intersect", "invert": True}, {}, {"invert": True, "mode": "subtract"}, {}, {"mode": "intersect"}]}}],
        links=six, n=8)
    if cube:
        m.append(("key: node LUT with a blurred matte", {"nodes": [corr("n1", dict(G, qualifier=fin(Q, blurRadius=20))), node_lut(cube, 0.8)]}))
    return m


def run_matte(backend, cube=None):
    """Soft edges: max <= 2 of 255. A hard edge (no softness) is a step: a
    pixel sitting exactly on it flips with a last-bit difference of the GPU's
    float maths, so those graphs (name contains "hard") take p99.9 <= 1. A
    GLES driver may evaluate mod / division at lower precision: there every
    graph takes p99.9 <= 1. The alpha output makes a new alpha, which may be
    rounded the other way (--seen)."""
    gles = "gles" in backend
    rc = 0
    for hard, alpha in ((False, False), (True, False), (False, True)):
        args = ["--cpu", "gcsgradegraph name=effect0", "--gpu", "gccgradegraph name=effect0", "--ref",
                "--input", "pattern:640x360:alpha", "--input", "pattern:333x517",
                "--bar", "colorbalance", "--bar-cmp", "A-B", "--bar-mean", "1.0"]
        args += ["--bar-p999", "1"] if (hard or gles) else ["--bar-max", "2"]
        for name, g in matte_graphs(None if gles else cube) + key_graphs(None if gles else cube):
            if ("hard" in name) != hard or ("alpha output" in name) != alpha:
                continue
            print(f"# {name}: {point(g)[:160]}", flush=True)
            args += ["--point", point(g)]
        rc |= run(backend, args + (["--seen"] if alpha else []))
    return rc


def run_matte_where(backend, cube=None):
    """The matte selects the documented part: a window at pan 25 / tilt 75 is
    in the upper left (WindowOverlay geometry, v = 0 at the top), a luma
    qualifier changes only dark pixels; on the GPU (B) and the CPU (A)."""
    import numpy as np
    G = {"gain-master": 1.8, "lift-master": 0.1}
    pts = [point({"nodes": []}),
           point({"nodes": [corr("n1", dict(G, windows=[win("circle", pan=25, tilt=75, size=20, soft1=0)]))]}),
           point({"nodes": [corr("n1", dict(G, windows=[win("circle", pan=25, tilt=75, size=20, soft1=0,
                                                                invert=True)]))]}),
           point({"nodes": [corr("n1", dict(G, qualifier=qual("lum", lum={"low": 0, "high": 30})))]})]
    tracked = len(pts) + (0 if "gles" in backend else 4)
    gles = "gles" in backend            # no 3D textures there
    if not gles:
        w = [win("circle", pan=25, tilt=75, size=20, soft1=0)]
        plain = lut("n1~lut", cube)
        pts += [point({"nodes": [corr("n1", {"windows": w}), node_lut(cube)]}),
                point({"nodes": [corr("n1", G), node_lut(cube)]}), point({"nodes": [corr("n1", G), plain]}),
                point({"nodes": [corr("n1", dict(G, windows=w)), node_lut(cube)]})]
    # the first window, brought to its place by its track
    pts.append(point({"nodes": [corr("n1", dict(G, windows=[dict(win("circle", pan=40, tilt=55, size=10, soft1=0),
                                                                track={"x": -15, "y": 20, "s": 2, "r": 30})]))]}))
    W, H = 640, 360
    with tempfile.TemporaryDirectory(prefix="gg-where-") as d:
        if dump_run(backend, pts, f"pattern:{W}x{H}", d):
            return 2

        def img(path, i):
            a = np.fromfile(os.path.join(d, f"{path}_{i}.rgba"), dtype=np.uint8)
            return a.reshape(H, W, 4)[:, :, :3].astype(np.float64) / 255.0
        bad = 0
        yy, xx = np.mgrid[0:H, 0:W]
        r = H * 0.25 * 20 / 50
        inside = (xx + 0.5 - 0.25 * W) ** 2 + (yy + 0.5 - 0.25 * H) ** 2 < (r - 2) ** 2
        outside = (xx + 0.5 - 0.25 * W) ** 2 + (yy + 0.5 - 0.25 * H) ** 2 > (r + 2) ** 2
        for path in ("A", "B"):
            inp = img(path, 0)
            d1 = np.abs(img(path, 1) - inp).mean(axis=2)
            d2 = np.abs(img(path, 2) - inp).mean(axis=2)
            d3 = np.abs(img(path, 3) - inp).mean(axis=2)
            luma = 100 * (inp @ np.array([0.2126, 0.7152, 0.0722]))
            dark, light = luma < 28, luma > 32
            res = [("window: inside changed", d1[inside].mean() > 0.05),
                   ("window: outside unchanged", d1[outside].max() == 0),
                   ("window inverted: inside unchanged", d2[inside].max() == 0),
                   ("window inverted: outside changed", d2[outside].mean() > 0.05),
                   ("qualifier: dark pixels changed", d3[dark].mean() > 0.05),
                   ("qualifier: light pixels unchanged", d3[light].max() == 0),
                   ("track: moves and sizes the window", np.abs(img(path, tracked) - img(path, 1))[inside | outside].max() <= 1.01 / 255)]
            if not gles:
                d4 = np.abs(img(path, 4) - inp).mean(axis=2)
                d7 = np.abs(img(path, 7) - inp).mean(axis=2)
                res += [("node LUT: inside the window changed", d4[inside].mean() > 0.01),
                        ("node LUT: outside the window unchanged", d4[outside].max() == 0),
                        ("no matte: node LUT == plain LUT node", bool((img(path, 5) == img(path, 6)).all())),
                        ("corrections + LUT: inside == without the window",
                         np.abs(img(path, 7) - img(path, 5))[inside].max() <= 1.01 / 255),
                        ("corrections + LUT: outside unchanged", d7[outside].max() == 0)]
            for name, ok in res:
                print(f"matte-where [{'GPU' if path == 'B' else 'CPU'}] {name} | {'PASS' if ok else 'FAIL'}", flush=True)
                bad += 0 if ok else 1
    return 1 if bad else 0


def run_key_where(backend):
    """What each key control does, measured on the key itself (GPU and CPU):
    drawn discs are qualified by luma, the key goes into a node that turns
    black into white, so its output is the key."""
    import numpy as np
    BLACK, WHITE = {"gain-master": 0}, {"offset-master": 1}
    LUM = qual("lum", lum={"low": 50, "high": 100})
    BIG, SPECK, DOT = 40, 3, 0.8          # sizes; radius = size * H / 200

    def disc(size, pan=50):
        return win("circle", size=size, pan=pan, soft1=0)

    def shapes(draw, key=None, mixers=None, klinks=None, extra=None, **f):
        """draw: [(WHITE | BLACK, window)] onto black -> the key of a luma qualifier."""
        nodes, links, prev = [corr("s0", BLACK)], [L("src", "s0")], "s0"
        for i, (p, w) in enumerate(draw):
            nodes.append(corr(f"s{i + 1}", dict(p, windows=[w])))
            links.append(L(prev, f"s{i + 1}"))
            prev = f"s{i + 1}"
        nodes += [corr("q", {"qualifier": fin(LUM, **f)}), corr("b", BLACK), corr("z", dict(WHITE, key=key or {}))]
        links += [L(prev, "q"), L("src", "b"), L("b", "z"), L("z", "out")]
        nodes += extra or []
        links += [L("src", n["id"]) for n in extra or []]
        return point({"nodes": nodes, "links": links, "keyMixers": mixers or [], "keyLinks": klinks or [L("q", "z")]})
    one = [(WHITE, disc(BIG))]
    speck = one + [(WHITE, disc(SPECK, 85))]
    hole = one + [(BLACK, disc(SPECK))]
    dots = one + [(WHITE, disc(DOT, 85)), (BLACK, disc(DOT))]
    small = [corr("w", {"windows": [disc(BIG / 2)]})]

    def mix(**second):
        return dict(extra=small, mixers=[{"id": "k", "params": {"inputs": [{}, second]}}],
                    klinks=[L("q", "k", 0), L("w", "k", 1), L("k", "z")])
    cases = [("base", shapes(one)), ("grow", shapes(one, morph="grow", radius=50)), ("shrink", shapes(one, morph="shrink", radius=50)),
             ("grow3", shapes(one, morph="grow", radius=50, iterations=3)), ("speck", shapes(speck)),
             ("open", shapes(speck, morph="open", radius=100)), ("hole", shapes(hole)), ("close", shapes(hole, morph="close", radius=100)),
             ("cleanb", shapes(dots, cleanBlack=100)), ("cleanw", shapes(dots, cleanWhite=100)), ("denoise", shapes(dots, denoise=100)),
             ("blur30", shapes(one, blurRadius=30)), ("blur100", shapes(one, blurRadius=100)),
             ("out", shapes(one, blurRadius=30, inOutRatio=100)), ("in", shapes(one, blurRadius=30, inOutRatio=-100)),
             ("post", shapes(one, blurRadius=10, postFilter=100)), ("blur10", shapes(one, blurRadius=10)),
             ("tone", shapes(one, highlight=25)), ("half", shapes(one, {"outGain": 0.5})), ("inv", shapes(one, {"inInvert": True})),
             ("kblur", shapes(one, {"inBlurR": 30, "inBlurHV": 100})),
             ("add", shapes(speck, **mix(mode="add"))), ("sub", shapes(one, **mix(mode="subtract"))),
             ("sect", shapes(one, **mix(mode="intersect")))]
    bad = 0
    radii = {}
    for H in (360, 1080):
        W = H * 16 // 9
        with tempfile.TemporaryDirectory(prefix="gg-key-") as d:
            if dump_run(backend, [c[1] for c in cases], f"pattern:{W}x{H}", d):
                return 2
            for path in ("A", "B"):
                K = {}
                for i, (name, _p) in enumerate(cases):
                    a = np.fromfile(os.path.join(d, f"{path}_{i}.rgba"), dtype=np.uint8).reshape(H, W, 4)
                    K[name] = a[:, :, 0].astype(np.float64) / 255
                area = {n: k.sum() for n, k in K.items()}
                rad = {n: math.sqrt(v / math.pi) / H * 100 for n, v in area.items()}      # % of the height
                radii[(H, path)] = rad

                def edge(name, axis=1):
                    """sigma of the edge at the disc's side, % of the height"""
                    line = K[name][H // 2, W // 2:] if axis else K[name][H // 2:, W // 2]
                    g = np.abs(np.diff(line))
                    x = np.arange(len(g))
                    mean = (g * x).sum() / g.sum()
                    return math.sqrt((g * (x - mean) ** 2).sum() / g.sum()) / H * 100
                rs, rb = SPECK / 2, BIG / 2
                at = lambda n, pan: K[n][H // 2, int(W * pan / 100)]  # noqa: E731
                rim = W // 2 + int(H * rb / 100)       # the step over the picture's edge, 4 px wide
                jump = lambda n: float(K[n][H // 2, rim - 2] - K[n][H // 2, rim + 2])  # noqa: E731
                near = lambda x, y, tol: abs(x - y) <= tol  # noqa: E731
                res = [("base", near(rad["base"], rb, 0.1)),
                       ("grow by radius", near(rad["grow"], rb + 1, 0.25)), ("shrink by radius", near(rad["shrink"], rb - 1, 0.25)),
                       ("iterations", near(rad["grow3"], rb + 3, 0.35)),
                       ("open removes the speck only", at("speck", 85) == 1 and at("open", 85) == 0 and near(rad["open"], rb, 0.15)),
                       ("close fills the hole only", at("hole", 50) == 0 and at("close", 50) == 1 and near(rad["close"], rb, 0.15)),
                       ("clean black", at("cleanb", 85) < 0.02 and at("cleanb", 50) < 0.02 and near(rad["cleanb"], rb, 0.3)),
                       ("clean white", at("cleanw", 50) > 0.98 and at("cleanw", 85) > 0.98 and near(rad["cleanw"], rb, 0.3)),
                       ("denoise", at("denoise", 50) == 1 and at("denoise", 85) == 0 and near(rad["denoise"], rb, 0.15)),
                       ("blur 30", near(edge("blur30"), 1.2, 0.1)), ("blur 100", near(edge("blur100"), 4, 0.35)),
                       ("ratio out / in", rad["out"] > rb + 0.8 and rad["in"] < rb - 0.8),
                       ("post-filter: a step at the picture's edge again", jump("post") > 0.85 and jump("post") > jump("blur10") + 0.05),
                       ("highlight strength", near(K["tone"].max(), 0.25, 0.01)), ("output gain", near(K["half"].max(), 0.5, 0.01)),
                       ("input inverted", at("inv", 50) == 0 and at("inv", 95) == 1),
                       ("key input blur H only", near(edge("kblur"), 1.2, 0.1) and edge("kblur", 0) < 0.2),
                       ("mixer add", near(area["add"], area["speck"], area["base"] * 0.001)),
                       ("mixer subtract", near(area["sub"], area["base"] * 0.75, area["base"] * 0.01)),
                       ("mixer intersect", near(area["sect"], area["base"] * 0.25, area["base"] * 0.01))]
                print(f"   step at the picture's edge: blur {jump('blur10'):.2f}, blur + post-filter {jump('post'):.2f}", flush=True)
                for name, ok in res:
                    print(f"key-where [{'GPU' if path == 'B' else 'CPU'} {H}p] {name} | {'PASS' if ok else 'FAIL'}", flush=True)
                    bad += 0 if ok else 1
                if any(not ok for _n, ok in res):
                    print("   radii", {k: round(v, 2) for k, v in rad.items()}, "edges",
                          {n: round(edge(n), 3) for n in ("blur30", "blur100", "kblur")}, flush=True)
    for path in ("A", "B"):
        diff = {n: round(radii[(360, path)][n] - radii[(1080, path)][n], 2) for n in radii[(360, path)]}
        worst = max(abs(v) for v in diff.values())
        print(f"key-where [{path}] 360p and 1080p alike (worst {worst} % of the height) | {'PASS' if worst <= 0.35 else 'FAIL'}", diff, flush=True)
        bad += 0 if worst <= 0.35 else 1
    return 1 if bad else 0


def run_detail_sizes(backend):
    """Mid/Detail on frame sizes that stress its grid: odd, portrait, smaller than the grid, HD."""
    args = ["--cpu", "gcsgradegraph name=effect0", "--gpu", "gccgradegraph name=effect0", "--ref"]
    for size in ("333x517", "121x67", "360x640", "1920x1080"):
        args += ["--input", f"pattern:{size}"]
    for p in (P9, P10, P11):
        args += ["--point", point({"nodes": [corr("n1", p), corr("n2", {"mid-detail": -40, "saturation": 1.2})]})]
    return run(backend, args + ["--bar", "colorbalance", "--bar-cmp", "A-B", "--bar-max", "2", "--bar-mean", "1.0"])


def FX(kind, on=True, **params):
    return {"type": kind, "enabled": on, "params": params}


def fx_graphs(cube):
    """(name, graph): the effects of a node (gstgradefxcommon.h)."""
    m = []
    def one(name, *fx, **p):
        m.append((name, {"nodes": [corr("n1", dict(p, fx=list(fx)))]}))
    for s in (3, 12, 30, 60, 100):
        one(f"blur {s}", FX("blur", strength=s))
    one("blur across only", FX("blur", strength=40, direction=100))
    one("blur down, a little across", FX("blur", strength=50, direction=-70))
    for s in (2, 7, 20, 55, 100):
        one(f"mosaic {s}", FX("mosaic", size=s))
    one("sharpen", FX("sharpen", amount=60, radius=60))
    one("sharpen wide, threshold", FX("sharpen", amount=100, radius=100, threshold=40))
    one("glow", FX("glow"))
    one("glow low threshold, wide", FX("glow", amount=100, threshold=20, radius=100))
    one("vignette", FX("vignette"))
    one("vignette white, hard", FX("vignette", amount=-80, size=40, softness=0))
    one("grain", FX("grain"))
    one("grain coarse, coloured", FX("grain", amount=100, size=100, colour=100))
    one("crop", FX("crop", left=10, right=25, top=5.3))
    one("crop soft", FX("crop", left=2, right=30, top=20, bottom=10, softness=60))
    for p in ({}, {"vertical": True}, {"horizontal": False, "vertical": True}):
        one(f"flip {p}", FX("flip", **p))
    for a in (1.5, -20, 90, 180, -135):
        one(f"rotate {a}", FX("rotate", angle=a))
    one("rotate, no empty corners", FX("rotate", angle=7, fill=True))
    one("rotate, then a crop and a blur", FX("rotate", angle=30), FX("crop", left=20), FX("blur", strength=20))
    one("rotated in a window", FX("rotate", angle=180), windows=[win("circle", size=50, soft1=10)])
    one("two and one switched off, then a correction", FX("blur", strength=15), FX("mosaic", False), FX("grain", amount=40), **C2)
    one("composite mode", FX("blur", strength=30), **{"composite-mode": "overlay"})
    w = [win("circle", size=50, soft1=10)]
    one("crop, then a blur", FX("crop", left=30, bottom=20), FX("blur", strength=60))
    one("crop, then a small mosaic", FX("crop", left=30, bottom=20), FX("mosaic", size=6))
    one("mosaic in a window", FX("mosaic"), windows=w)
    one("blur in a window with a correction", FX("blur", strength=40), windows=w, **{"gain-master": 1.4})
    one("blur with a qualifier that has finesse", FX("blur", strength=40),
        qualifier=dict(qual(lum={"low": 40, "high": 100, "lsoft": 20, "hsoft": 0}), finesse={"blurRadius": 20}), key={"outGain": 0.7})
    import maskfile as M
    edge = M.write(os.path.join(os.path.dirname(cube), "turned.gcsmask"), (1920, 1080), [(0, (-300, -200, 1000, 1000), 150, 150, M.disc(150, 0.4, 0.4), True)])
    for name, turn in (("flip", [FX("flip")]), ("rotate", [FX("rotate", angle=25, fill=True)]), ("flip and a rotate", [FX("flip"), FX("rotate", angle=-70)])):
        m.append((f"object mask after a {name}", {"nodes": [corr("n1", {"fx": turn}), corr("n2", dict(C2, **{"gain-master": 1.4}, objectMask={"layers": [edge]}))]}))
    pam = os.path.join(os.path.dirname(cube), "logo.pam")
    with open(pam, "wb") as f:          # colours, an edge of alpha, a hole
        f.write(b"P7 WIDTH 640 HEIGHT 480 DEPTH 4 MAXVAL 255 TUPLTYPE RGB_ALPHA ENDHDR\n")
        f.write(bytes(v for y in range(480) for x in range(640) for v in (
            x * 255 // 639, y * 255 // 479, 255 if (x // 40 + y // 40) % 2 else 40,
            0 if (x - 320) ** 2 + (y - 240) ** 2 < 3600 else min(255, x))))
    med = lambda **kw: {"id": "p", "type": "media", "enabled": True, "params": dict(kw, location=pam)}  # noqa: E731
    lay = lambda **kw: {"id": "l", "type": "layer", "enabled": True, "params": dict({"mode": "normal", "opacity": 1.0}, **kw)}  # noqa: E731
    top = [L("src", "n1"), L("n1", "l"), L("p", "l", 1), L("l", "out")]
    for name, kw, lk in (("fit", {}, {}), ("fill, moved", {"fit": "fill", "x": 13, "y": -20}, {}), ("small, half seen", {"scale": 17.5, "x": -30, "y": 25, "opacity": 55}, {}),
                         ("stretched, multiply", {"fit": "stretch"}, {"mode": "multiply", "opacity": 0.7}), ("large, luminosity", {"scale": 260}, {"mode": "luminosity"})):
        m.append((f"crop media {name}", {"nodes": [corr("n1", C2), med(**kw), lay(**lk)], "links": top}))
    m.append(("crop media below the clip, which is cropped", {"nodes": [corr("n1", {"fx": [FX("crop", left=30, softness=30)]}), med(fit="fill"), lay(mode="screen", opacity=0.8)],
              "links": [L("src", "n1"), L("n1", "l", 1), L("p", "l"), L("l", "out")]}))
    m.append(("crop media, graded and turned", {"nodes": [corr("n1", {}), med(scale=60), corr("n2", dict(C2, fx=[FX("rotate", angle=30)])), lay()],
              "links": [L("src", "n1"), L("n1", "l"), L("p", "n2"), L("n2", "l", 1), L("l", "out")]}))
    m.append(("crop media alone", {"nodes": [med(fit="fill")], "links": [L("p", "out")]}))
    m.append(("crop media that is not there: the clip", {"nodes": [corr("n1", C2), {"id": "p", "type": "media", "params": {"location": "/nothing.png"}}, lay()], "links": top}))
    m.append(("node LUT after a glow in a window", {"nodes": [corr("n1", {"fx": [FX("glow")], "windows": w}), node_lut(cube, 0.8), corr("n2", C2)]}))
    return m


def run_fx(backend, cube):
    """GPU = CPU. The edge of a mosaic's cell is a step: p99.9 there. Alpha: a blur changes it."""
    rc = 0
    turns = lambda name: any(k in name for k in ("crop", "flip", "rotate"))  # noqa: E731
    for step, turn in ((False, False), (True, False), (False, True)):
        args = ["--cpu", "gcsgradegraph name=effect0", "--gpu", "gccgradegraph name=effect0", "--ref",
                "--input", "pattern:640x360", "--input", "pattern:333x517", "--input", "pattern:1920x1080"]
        for name, g in fx_graphs(cube):
            if "LUT" in name and backend == "gpu-gles":         # no 3D textures there: LUTs do nothing
                continue
            if ("mosaic" in name) == step and turns(name) == turn:
                args += ["--point", point(g)]
        for g in ({"nodes": [corr("n1", {"fx": [FX("blur", strength=0), FX("glow", amount=0), FX("blur", False), FX("crop"), FX("rotate"), FX("flip", horizontal=False)]})]},
                  {"nodes": [corr("n1", {"fx": []})]}) if not step and not turn else ():
            args += ["--neutral", point(g)]
        rc |= run(backend, args + (["--seen"] if turn else []) + ["--bar", "colorbalance", "--bar-cmp", "A-B", "--bar-mean", "1.0"] + (["--bar-p999", "1"] if step
                                                 # (the software renderer rounds a little more: one pixel of a glow under a steep curve)
                                                 else ["--bar-max", "3" if turn or backend == "llvmpipe" else "2"]))
    return rc


def point(graph):
    s = json.dumps(graph, separators=(",", ":"))
    assert "=" not in s
    return "graph=" + s


def run(backend, args):
    print("+ run.sh", backend, " ".join(a if len(a) < 120 else a[:117] + "..." for a in args), flush=True)
    return subprocess.call([RUN, backend] + args)


def run_graphs(backend, cube):
    args = ["--cpu", "gcsgradegraph name=effect0", "--gpu", "gccgradegraph name=effect0", "--ref",
            "--input", "pattern:640x360:alpha", "--input", "cube",
            "--bar", "colorbalance", "--bar-cmp", "A-B", "--bar-max", "2", "--bar-mean", "1.0"]
    for name, g, neutral in graphs(cube):
        print(f"# {name}: {point(g)[:160]}", flush=True)
        args += ["--point", point(g)]
        if neutral:
            args += ["--neutral", point(g)]
    return run(backend, args)


def q(s):
    """A string property value inside a gst-launch description."""
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def props(p):
    return " ".join(f"{k}={q(v) if isinstance(v, str) else v}" for k, v in p.items())


def compat_chains(cube):
    """(name, nodes, bar max). The graph elements keep 16-bit intermediates
    where the old chain had 8 bits between nodes, so the difference is the old
    chain's own rounding, amplified by the steeper nodes after it. Measured
    2026-12-18 (NVIDIA): max 1 for the LUT chains, max 2 / mean ~0.2 for
    contrast+saturation+gamma chains (also the 2-node one of test_app_grade).
    The correctors carry lum-mix 0: this compares the graph against the old
    one-element-per-node chain on the maths both had (the default lum-mix 100
    compensation steepens the per-channel nodes and amplifies the old chain's
    8-bit rounding to max 3; lum-mix itself is covered by graphs/direction)."""
    def corr(nid, p, enabled=True):
        return {"id": nid, "type": "corrector", "enabled": enabled, "params": dict(p, **{"lum-mix": 0})}
    return [
        ("2 correctors (test_app_grade c1)", [corr("n1", C1), corr("n2", C2)], 2),
        ("corrector + LUT 0.8 + disabled corrector", [corr("n1", C5), lut("n2", cube, 0.8),
                                                       corr("n3", C3, enabled=False)], 1),
        ("LUT then corrector", [lut("n1", cube, 1.0), corr("n2", C4)], 1),
        ("5 nodes, steep", [corr("n1", C1), corr("n2", C2), lut("n3", cube, 0.8), corr("n4", C4),
                            corr("n5", C7)], 2),
    ]


def run_compat(backend, cube):
    rc = 0
    for name, nodes, bar_max in compat_chains(cube):
        g = json.dumps({"nodes": nodes}, separators=(",", ":"))
        old_gl, old_cpu = [], []
        for n in nodes:
            if not n.get("enabled", True):
                continue            # the old chain built a disabled node inactive
            if n["type"] == "corrector":
                old_gl.append(f"gccgrade {props(n['params'])}")
                old_cpu.append(f"gcsgrade {props(n['params'])}")
            else:
                p = n["params"]
                old_gl.append(f"gcclut3d lut-file={q(p['lut-file'])} intensity={p['intensity']}")
                # the old CPU registry chain of lut3d was the GPU element itself
                old_cpu.append(f"glupload ! glcolorconvert ! gcclut3d lut-file={q(p['lut-file'])} "
                               f"intensity={p['intensity']} ! glcolorconvert ! gldownload ! video/x-raw,format=RGBA")
        # identity = the swept "effect0" the harness needs; the point below
        # only sets a harmless identity property (an empty point would count
        # as neutral and demand B == N)
        old_gl_desc = " ! glcolorconvert ! ".join(old_gl) + " ! identity name=effect0"
        old_cpu_desc = " ! ".join(old_cpu) + " ! identity name=effect0"
        new_gl = (f"glupload ! glcolorconvert ! gccgradegraph graph={q(g)} ! glcolorconvert ! gldownload"
                  " ! identity name=effect0")
        new_cpu = f"gcsgradegraph graph={q(g)} ! identity name=effect0"
        common = ["--input", "pattern:640x360:alpha", "--input", "cube", "--point", "sleep-time=1",
                  "--bar", "colorbalance", "--bar-max", str(bar_max), "--bar-mean", "0.25"]
        print(f"# compat [{name}] 1: A = new CPU graph, B = old GL chain, C = new GL graph; "
              f"bar max {bar_max} on B-C (old GL vs new GL)", flush=True)
        rc |= run(backend, ["--cpu", new_cpu, "--gpu", old_gl_desc, "--export", new_gl] + common + ["--bar-cmp", "B-C"])
        print(f"# compat [{name}] 2: A = old CPU chain, C = new CPU graph; bar max {bar_max} on A-C "
              f"(old CPU vs new CPU)", flush=True)
        rc |= run(backend, ["--cpu", old_cpu_desc, "--export", new_cpu] + common + ["--bar-cmp", "A-C"])
    return rc


def with_defaults(graph, extra=None):
    """`graph` with NEW_DEFAULTS (then `extra`) written into every
    corrector's params."""
    g = json.loads(json.dumps(graph))
    for n in g.get("nodes", []):
        if n.get("type") == "corrector":
            p = dict(NEW_DEFAULTS)
            p.update(n.get("params", {}))
            p.update(extra or {})
            n["params"] = p
    return g


def per_channel(graph):
    """True when a corrector of `graph` has a per-channel adjustment (lum-mix
    at its default 100 then changes the picture)."""
    return any(n.get("type") == "corrector" and any(k in n.get("params", {}) for k in PER_CHANNEL)
               for n in graph.get("nodes", []))


def dump_run(backend, points, inp, outdir, env_extra=None, extra=()):
    """Runs the graph pair on `points` with GCS_EQUIV_DUMP; returns the exit
    status. Files: outdir/<path>_<point index>.rgba (paths A, B, R)."""
    env = dict(os.environ, GCS_EQUIV_DUMP=outdir)
    env.update(env_extra or {})
    args = [RUN, backend, "--cpu", "gcsgradegraph name=effect0", "--gpu", "gccgradegraph name=effect0",
            "--ref", "--input", inp, *extra]
    for p in points:
        args += ["--point", p]
    print("+ run.sh", backend, f"({len(points)} points, {inp}, dump {outdir})", flush=True)
    return subprocess.call(args, env=env, stdout=subprocess.DEVNULL)


def same_files(a, b):
    with open(a, "rb") as fa, open(b, "rb") as fb:
        return fa.read() == fb.read()


def run_defaults(backend, cube):
    base = os.environ.get("GG_BASE_EQUIV_OUT")
    gs = [(n, g) for n, g, _ in graphs(cube)]
    gs += [(f"single corrector C{i + 1}", {"nodes": [corr("n1", c)]}) for i, c in enumerate(CS)]
    gs = [(n, g) for n, g in gs if "primaries" not in n and "new params" not in n
          and "lum-mix" not in n]
    plain = [point(g) for _, g in gs]
    explicit = [point(with_defaults(g)) for _, g in gs]
    lm0 = [point(with_defaults(g, {"lum-mix": 0})) for _, g in gs]
    pc = [per_channel(g) for _, g in gs]
    rc = 0
    # the 4096x4096 cube (every RGB value) dumps ~64 MB per graph and path,
    # ~25 GB in all: opt-in with GG_DEFAULTS_CUBE=1
    inputs = ["pattern:640x360:alpha", "pattern:1920x1080"]
    if os.environ.get("GG_DEFAULTS_CUBE") == "1":
        inputs.append("cube")
    for inp in inputs:
        with tempfile.TemporaryDirectory(prefix="gg-def-") as d:
            dp, de, db, d0 = (os.path.join(d, x) for x in ("plain", "explicit", "base", "lm0"))
            for x in (dp, de, db, d0):
                os.mkdir(x)
            if dump_run(backend, plain, inp, dp) or dump_run(backend, explicit, inp, de):
                return 2
            if base and dump_run(backend, lm0, inp, d0):
                return 2
            if base and dump_run(backend, plain, inp, db, {"GCS_EQUIV_OUT": base}):
                return 2
            bad = 0
            for i, (name, _) in enumerate(gs):
                for path in ("A", "B", "R"):
                    f = f"{path}_{i}.rgba"
                    if not same_files(os.path.join(dp, f), os.path.join(de, f)):
                        print(f"FAIL defaults [{inp}] {name}: path {path} differs with explicit defaults")
                        bad += 1
                    if base and not pc[i] and not same_files(os.path.join(dp, f), os.path.join(db, f)):
                        print(f"FAIL defaults [{inp}] {name}: path {path} differs from the base build")
                        bad += 1
                    if base and not same_files(os.path.join(d0, f), os.path.join(db, f)):
                        print(f"FAIL defaults [{inp}] {name}: path {path} with lum-mix 0 differs from the "
                              "base build")
                        bad += 1
            print(f"defaults [{inp}]: {len(gs)} graphs x paths A/B/R, explicit defaults"
                  + (f"; base build: {pc.count(False)} graphs without per-channel adjustments as they "
                     f"are, all {len(gs)} with lum-mix 0" if base else "")
                  + f": {'PASS' if not bad else f'{bad} FAIL'}", flush=True)
            rc |= 1 if bad else 0
    return rc


def direction_cases():
    """(name, params, check). check(inp, out) -> (ok, measurement text); inp/out
    are float arrays (N, 3) in [0,1]."""
    import numpy as np

    def luma(x):
        return x @ np.array([0.2126, 0.7152, 0.0722])

    def cbcr(x):
        y = luma(x)
        return (x[:, 2] - y) / 1.8556, (x[:, 0] - y) / 1.5748

    def hue_check(deg):
        def f(i, o):
            cb0, cr0 = cbcr(i)
            cb1, cr1 = cbcr(o)
            c0 = np.hypot(cb0, cr0)
            # unclipped, clearly coloured pixels
            m = (c0 > 0.08) & (o.min(1) > 0.01) & (o.max(1) < 0.99)
            d = np.degrees(np.arctan2(cr1[m], cb1[m]) - np.arctan2(cr0[m], cb0[m]))
            d = (d + 180.0) % 360.0 - 180.0
            med = float(np.median(d))
            dl = float(np.abs(luma(o[m]) - luma(i[m])).mean() * 255)
            want = (deg + 180.0) % 360.0 - 180.0
            err = min(abs(med - want), 360 - abs(med - want))
            return err < 2.0 and dl < 1.0, f"median CbCr angle shift {med:+.2f} deg (want {want:+.0f}), mean |dY| {dl:.2f}/255 on {m.sum()} px"
        return f

    def lummix_check(i, o, o0):
        m = (o0.max(1) < 0.99) & (o.max(1) < 0.99) & (o.min(1) > 0.01)
        d1 = float(np.abs(luma(o[m]) - luma(i[m])).mean() * 255)
        d0 = float(np.abs(luma(o0[m]) - luma(i[m])).mean() * 255)
        return d1 < 1.0 and d0 > 5.0, f"mean |dY| vs input: lum-mix 100 {d1:.2f}/255, lum-mix 0 {d0:.2f}/255"

    def chroma(x):
        return x.max(1) - x.min(1)

    def boost_check(sign):
        def f(i, o):
            c0, c1 = chroma(i), chroma(o)
            ok_px = (o.max(1) < 0.99) & (o.min(1) > 0.01)
            lo, hi = (c0 > 0.05) & (c0 < 0.25) & ok_px, (c0 > 0.75) & ok_px
            rlo = float((c1[lo] / c0[lo]).mean() - 1.0) * 100
            rhi = float((c1[hi] / c0[hi]).mean() - 1.0) * 100
            if sign > 0:
                ok = rlo > 50.0 and rlo > 3 * abs(rhi)
            else:
                ok = rhi < -50.0 and -rhi > 3 * abs(rlo)
            return ok, f"mean relative chroma change: low-chroma px {rlo:+.1f}%, high-chroma px {rhi:+.1f}%"
        return f

    def tonal_check(which, sign):
        def f(i, o):
            y0, y1 = luma(i), luma(o)
            dark, mid, bright = y0 < 0.3, (y0 > 0.45) & (y0 < 0.55), y0 > 0.7
            dd = float((y1 - y0)[dark].mean() * 255)
            dm = float(np.abs(y1 - y0)[mid].mean() * 255)
            db = float((y1 - y0)[bright].mean() * 255)
            tgt, other = (dd, db) if which == "s" else (db, dd)
            ok = tgt * sign > 5.0 and abs(other) < 0.5 and dm < 1.5
            return ok, f"mean dY: dark {dd:+.2f}, mid |dY| {dm:.2f}, bright {db:+.2f} (/255)"
        return f

    def soft_high(i, o, o0):
        # gain 1.6: the brightest third is flat white without High Soft, keeps its steps with it
        y = i.max(1)
        a, b = (y > 0.70) & (y < 0.75), y > 0.95
        s1, s0 = float((o.max(1)[b].mean() - o.max(1)[a].mean()) * 255), float((o0.max(1)[b].mean() - o0.max(1)[a].mean()) * 255)
        return s1 > 5.0 and s0 < 1.0 and o.max() <= 1.0, f"steps in the blown highlights: {s1:.1f}/255, without High Soft {s0:.1f}"

    def levels(lo, hi):
        def f(i, o):
            return abs(o.min() - lo) < 0.006 and abs(o.max() - hi) < 0.006, f"output {o.min():.3f}..{o.max():.3f} (want {lo}..{hi})"
        return f

    CV = "m:0,0;0.5,0.8;1,1"

    def half(i, o, o0):
        # intensity 50: half way between the input and the full curve
        d = float(np.abs(o - (i + o0) / 2).mean() * 255)
        return d < 1.0 and np.abs(o0 - i).mean() * 255 > 10, f"mean distance from the half-way picture {d:.2f}/255"

    def same_g(i, o, o0):
        d, r = float(np.abs(o[:, 1] - i[:, 1]).max() * 255), float(np.abs(o[:, 0] - o0[:, 0]).max() * 255)
        return d <= 1.0 and r <= 1.0, f"intensity g 0: g changed by max {d:.1f}/255, r differs from the full curve by max {r:.1f}"

    def luma_only(i, o):
        # brightness lifted, colour differences (R-G, B-G) of unclipped pixels kept
        m = (o.max(1) < 0.99) & (o.min(1) > 0.01)
        d = (o - i)[m]
        spread = float((d.max(1) - d.min(1)).max() * 255)
        lift = float((luma(o) - luma(i))[m].mean() * 255)
        return spread <= 1.01 and lift > 10, f"mean dY {lift:+.1f}/255, channels move apart by max {spread:.1f}/255 on {m.sum()} px"

    def luma_only_mix(i, o):
        m = (o.max(1) < 0.99) & (o.min(1) > 0.01)
        dy = float(np.abs((luma(o) - luma(i))[m]).max() * 255)
        moved = float(np.abs((o - i)[m]).max() * 255)
        return dy <= 1.01 and moved > 5, f"luma moves by max {dy:.2f}/255, a channel by max {moved:.1f}/255 on {m.sum()} px"

    def detail(sign):
        def f(i, o):
            # the pattern is 640 x 360 noise: its own detail around mid grey grows / shrinks, colour stays
            y0, y1 = luma(i), luma(o)
            m = (o.max(1) < 0.99) & (o.min(1) > 0.01) & (np.abs(y0 - 0.5) < 0.25)
            slope = float(np.polyfit(y0[m], y1[m], 1)[0])
            d = (o - i)[m]
            spread = float((d.max(1) - d.min(1)).max() * 255)
            ok = (slope > 1.15 if sign > 0 else slope < 0.88) and spread <= 1.01
            return ok, f"detail contrast x{slope:.2f}, channels move apart by max {spread:.1f}/255"
        return f

    # what DaVinci Resolve makes of a grey ramp (stills, 2026-12-24): input -> output, of 255
    def resolve(points):
        def f(i, o):
            worst = 0.0
            for x, want in points:
                m = np.abs(i * 255 - x) < 0.6
                worst = max(worst, float(np.abs(o[m] * 255 - i[m] * 255 + x - want).max())) if m.any() else worst
            return worst < 2.1, f"at most {worst:.1f}/255 from Resolve"
        return f

    RC = "r:0,0;0.5,0.7;1,1"
    SIDES = {"soft1": 40, "soft2": 0, "soft3": 20, "soft4": 0}

    def black(w):
        # black inside the window: what is missing from the picture is the window's weight
        return {"gain-master": 0, "windows": [w]}

    def weight(i, o, m):
        return 1.0 - float(o[m].sum() / i[m].sum())

    def mask(points):
        # (row, column, wanted weight) in the 640 x 360 pattern, a 9 x 9 block around each
        def f(i, o):
            rows, cols = np.divmod(np.arange(len(i)), 640)
            got = [weight(i, o, (abs(rows - y) < 5) & (abs(cols - x) < 5)) for y, x, _ in points]
            return all(abs(g - p[2]) < 0.05 for g, p in zip(got, points)), \
                "weights " + ", ".join(f"{g:.2f} (want {p[2]})" for g, p in zip(got, points))
        return f

    def HUE(sym):
        return {"gain-master": 0, "qualifier": qual(hue={"center": 50, "width": 20, "soft": 20, "sym": sym})}

    def hue_sides(left, right):
        # the middle third of the 20 wide fall-off on each side of the range 40..60
        def f(i, o):
            mx, mn = i.max(1), i.min(1)
            c = np.maximum(mx - mn, 1e-9)
            r, g, b = i.T
            hd = np.where(mx == r, 60 * np.mod((g - b) / c, 6), np.where(mx == g, 60 * ((b - r) / c + 2), 60 * ((r - g) / c + 4)))
            h = np.mod(hd - 280, 360) / 3.6
            ok = mx - mn > 0.2
            lo, hi = weight(i, o, ok & (h > 27) & (h < 33)), weight(i, o, ok & (h > 67) & (h < 73))
            return abs(lo - left) < 0.05 and abs(hi - right) < 0.05, f"weight left {lo:.2f} (want {left}), right {hi:.2f} (want {right})"
        return f

    def all3(n, v):
        return {f"{n}-{c}": v for c in "rgb"}

    return [
        ("clip-high-soft 60, gain 1.6", {"gain-master": 1.6, **all3("clip-high-soft", 60)},
         ("vs", {"gain-master": 1.6}, soft_high)),
        ("clip-low 70, clip-high 30: output levels", {**all3("clip-low", 70), **all3("clip-high", 30)}, levels(0.2, 0.8)),
        ("curve intensity 50", {"curve-points": CV, "curve-intensity-master": 50}, ("vs", {"curve-points": CV}, half)),
        ("composite multiply, neutral node", {"composite-mode": "multiply"},
         lambda i, o: (float(np.abs(o - i * i).max()) < 1.01 / 255, f"off x*x by max {np.abs(o - i * i).max() * 255:.2f}/255")),
        ("mid-detail +100", {"mid-detail": 100}, detail(+1)),
        ("mid-detail -100", {"mid-detail": -100}, detail(-1)),
        ("log shadow 0.2 = Resolve", all3("log-shadow", 0.2),
         resolve([(16, 29), (32, 42), (48, 55), (64, 68), (80, 82), (96, 96), (128, 128), (208, 208)])),
        ("log shadow 0.2, low range 0.2 = Resolve", {**all3("log-shadow", 0.2), "log-low-range": 0.2},
         resolve([(16, 22), (32, 35), (48, 49), (64, 64), (96, 96), (160, 160)])),
        ("log midtone 0.2, low range 0.2 = Resolve", {**all3("log-midtone", 0.2), "log-low-range": 0.2},
         resolve([(24, 24), (48, 51), (60, 69), (72, 84), (84, 97), (96, 109), (108, 120), (120, 130), (132, 138), (144, 146), (180, 180)])),
        ("log highlight 0.2, high range 0.7 = Resolve", {**all3("log-highlight", 0.2), "log-high-range": 0.7},
         resolve([(96, 96), (156, 156), (180, 184), (192, 201), (204, 221), (216, 241), (240, 255)])),
        ("log highlight -0.2 = Resolve", all3("log-highlight", -0.2),
         resolve([(96, 96), (144, 142), (168, 162), (192, 182), (216, 201), (240, 220), (252, 230)])),
        ("log midtone 0.2 = Resolve", all3("log-midtone", 0.2),
         resolve([(32, 32), (64, 64), (80, 83), (96, 103), (112, 120), (128, 134), (144, 146), (160, 160), (208, 208)])),
        ("log highlight 0.2 = Resolve", all3("log-highlight", 0.2),
         resolve([(32, 32), (96, 96), (128, 128), (144, 147), (160, 169), (176, 192), (192, 215), (208, 239), (224, 255)])),
        ("luma curve", {"curve-points": "y:0,0;0.4,0.6;1,1"}, luma_only),
        ("luma curve, intensity 0", {"curve-points": "y:0,0;0.4,0.6;1,1", "curve-intensity-master": 0},
         lambda i, o: (bool((i == o).all()), "identical to the input")),
        ("curve intensity g 0", {"curve-points": "r:0,0;0.5,0.8;1,1|g:0,0;0.5,0.8;1,1", "curve-intensity-g": 0, "lum-mix": 0},
         ("vs", {"curve-points": "r:0,0;0.5,0.8;1,1|g:0,0;0.5,0.8;1,1", "lum-mix": 0}, same_g)),
        ("lum-mix leaves the Offset wheel alone", {"offset-r": 0.15, "offset-b": -0.1},
         ("vs", {"offset-r": 0.15, "offset-b": -0.1, "lum-mix": 0},
          lambda i, o, o0: (float(np.abs(o - o0).max()) < 1.01 / 255, f"100 and 0 apart by max {np.abs(o - o0).max() * 255:.2f}/255"))),
        ("lum-mix 100 vs 0, r curve", {"curve-points": RC}, ("vs", {"curve-points": RC, "lum-mix": 0}, lummix_check)),
        ("Y values: brightness only", {"lift-y": 0.05, "gamma-y": 0.2, "gain-y": 1.1}, luma_only),
        ("Y values and the luma curve, lum-mix 0", {"gain-y": 1.4, "lift-y": 0.1, "curve-points": "y:0,0;0.4,0.6;1,1", "lum-mix": 0},
         lambda i, o: (bool((i == o).all()), "identical to the input")),
        ("linear window: Soft 1-4 = top, bottom, left, right", black(win("linear", softSides=True, **SIDES)),
         mask([(180, 320, 1), (54, 320, .5), (300, 320, 0), (180, 212, .5), (180, 425, 0)])),
        ("linear window without softSides: Soft 1 all around", black(win("linear", **SIDES)),
         mask([(54, 320, .5), (306, 320, .5), (180, 194, .5), (180, 446, .5)])),
        ("polygon window: Inside 20, Outside 40", black(win("polygon", points=SQUARE, softSides=True, inside=20, outside=40)),
         mask([(180, 320, 1), (126, 320, 1), (90, 320, .667), (54, 320, .333), (14, 320, 0)])),
        ("polygon window without softSides: Soft 1 outwards", black(win("polygon", points=SQUARE, soft1=40, inside=20, outside=9)),
         mask([(100, 320, 1), (54, 320, .5)])),
        ("hue sym -100: hard on the right", HUE(-100), hue_sides(.5, 0)),
        ("hue sym 0: both the same", HUE(0), hue_sides(.5, .5)),
        ("hue sym 100: hard on the left", HUE(100), hue_sides(0, .5)),
        ("mixer: red and blue swapped", {"mix-lum": 0, "mix-r-r": 0, "mix-r-b": 1, "mix-b-b": 0, "mix-b-r": 1},
         lambda i, o: (float(np.abs(o - i[:, ::-1]).max()) < 1.01 / 255, f"off by max {np.abs(o - i[:, ::-1]).max() * 255:.2f}/255")),
        ("mixer, Preserve Luminance", {"mix-r-g": 0.1, "mix-g-g": 0.85, "mix-b-r": 0.05}, luma_only_mix),
        ("mixer, Monochrome = saturation 0", {"mix-mono": 1, "mix-r-g": 0.7}, ("vs", {"saturation": 0},
         lambda i, o, o0: (float(np.abs(o - o0).max()) < 1.01 / 255, f"apart by max {np.abs(o - o0).max() * 255:.2f}/255"))),
        ("mixer, Monochrome of blue only", {"mix-mono": 1, "mono-r": 0, "mono-g": 0, "mono-b": 1},
         lambda i, o: (float(np.abs(o - i[:, 2:3]).max()) < 1.01 / 255, f"off by max {np.abs(o - i[:, 2:3]).max() * 255:.2f}/255")),
        ("hue +30", {"hue": 30}, hue_check(30)),
        ("hue -90", {"hue": -90}, hue_check(-90)),
        ("hue 180", {"hue": 180}, hue_check(180)),
        ("lum-mix 100 vs 0, gain-r 1.4 + temperature 0.5", {"lum-mix": 100, "gain-r": 1.4, "temperature": 0.5},
         ("vs", {"lum-mix": 0, "gain-r": 1.4, "temperature": 0.5}, lummix_check)),
        ("lum-mix missing (default 100) vs 0, gain-r 1.4 + temperature 0.5", {"gain-r": 1.4, "temperature": 0.5},
         ("vs", {"lum-mix": 0, "gain-r": 1.4, "temperature": 0.5}, lummix_check)),
        ("color-boost +100", {"color-boost": 100}, boost_check(+1)),
        ("color-boost -100", {"color-boost": -100}, boost_check(-1)),
        ("shadows +100", {"shadows": 100}, tonal_check("s", +1)),
        ("shadows -100", {"shadows": -100}, tonal_check("s", -1)),
        ("highlights +100", {"highlights": 100}, tonal_check("h", +1)),
        ("highlights -100", {"highlights": -100}, tonal_check("h", -1)),
    ]


def run_direction(backend):
    import numpy as np
    cases = direction_cases()
    points = []
    for _, p, chk in cases:
        points.append(point({"nodes": [corr("n1", p)]}))
        if isinstance(chk, tuple):
            points.append(point({"nodes": [corr("n1", chk[1])]}))
    with tempfile.TemporaryDirectory(prefix="gg-dir-") as d:
        # identity first: the input as the paths see it (point 0)
        if dump_run(backend, [point({"nodes": []})] + points, "pattern:640x360", d):
            return 2

        def img(path, i):
            a = np.fromfile(os.path.join(d, f"{path}_{i}.rgba"), dtype=np.uint8)
            return a.reshape(-1, 4)[:, :3].astype(np.float64) / 255.0

        bad = 0
        for path in ("B", "R"):
            inp = img(path, 0)
            k = 1
            for name, _, chk in cases:
                out = img(path, k)
                k += 1
                if isinstance(chk, tuple):
                    ok, txt = chk[2](inp, out, img(path, k))
                    k += 1
                else:
                    ok, txt = chk(inp, out)
                print(f"direction [{'GPU' if path == 'B' else 'CPU'}] {name}: {txt} | {'PASS' if ok else 'FAIL'}",
                      flush=True)
                bad += 0 if ok else 1
    return 1 if bad else 0


def key_values(kf, t):
    """The documented meaning of {"kf": [...]} at media time t."""
    kf = sorted(kf, key=lambda k: k["t"])
    if t <= kf[0]["t"]:
        return kf[0]["v"]
    for a, b in zip(kf, kf[1:]):
        if a["t"] <= t < b["t"]:
            return a["v"] if a.get("hold") else a["v"] + (b["v"] - a["v"]) * (t - a["t"]) / (b["t"] - a["t"])
    return kf[-1]["v"]


def at_time(x, t):
    if isinstance(x, dict):
        return key_values(x["kf"], t) if "kf" in x else {k: at_time(v, t) for k, v in x.items()}
    return [at_time(v, t) for v in x] if isinstance(x, list) else x


def K(*tv, hold=()):
    return {"kf": [dict({"t": t, "v": v}, **({"hold": True} if t in hold else {})) for t, v in tv]}


def keyed_graphs(cube):
    """Every kind of number a node has, keyframed."""
    w = win("circle", size=K((0, 30), (2, 70)), pan=K((0, 20), (2, 80)), tilt=60, rotate=K((1, 0), (3, 90)), soft1=20,
            opacity=K((0, 100), (4, 40)))
    q = qual(lum={"on": True, "low": K((0, 10), (2, 50)), "high": 90, "lsoft": 10, "hsoft": 5})
    q["finesse"] = {"blurRadius": K((0, 0), (4, 40)), "blackClip": 0, "whiteClip": 100}
    return [
        ("primaries", {"nodes": [corr("n1", {"gain-master": K((0, 0.8), (2, 1.6)), "lift-b": K((1, 0), (3, 0.2)),
                                             "saturation": K((3, 0), (0, 1.5)), "curve-points": "m:0,0;0.4,0.3;1,1"}),
                                 corr("n2", {"contrast": 1.2, "mid-detail": K((0, -50), (4, 90))})]}),
        ("static keyframes", {"nodes": [corr("n1", {"gain-r": K((0, 0.5), (1.5, 1.4), (3, 1), hold=(0, 1.5)),
                                                    "log-shadow-g": K((0, 0.3), (3, -0.3))})]}),
        ("window", {"nodes": [corr("n1", {"gain-master": 1.5, "windows": [w]})]}),
        ("qualifier and key", {"nodes": [corr("n1", {"saturation": 0, "qualifier": q, "key": {"outGain": K((0, 1), (4, 0.2))}})]}),
        ("lut and layer", {"nodes": [lut("n1", cube, K((0, 0), (4, 1))), corr("n2", P1),
                                     {"id": "m1", "type": "layer", "enabled": True, "params": {"mode": "overlay", "opacity": K((1, 0), (2, 1))}}],
                           "links": [L("src", "n1"), L("src", "n2"), L("n1", "m1", 0), L("n2", "m1", 1), L("m1", "out")]}),
    ]


def run_keys(backend, cube):
    """Keyframed graphs: at every time the picture is byte-identical to the
    plain graph with that time's values (GPU, CPU and the no-GL path), also
    after jumping back and forth, and GPU = CPU while the time moves."""
    gs = keyed_graphs(cube)
    args = ["--cpu", "gcsgradegraph name=effect0", "--gpu", "gccgradegraph name=effect0", "--ref",
            "--input", "pattern:640x360:alpha", "--pts", "0,0.04,0.5,1.5,1.54,2,3.2,5,1,0"]
    for name, g in gs:
        args += ["--point", point(g)]
    rc = run(backend, args + ["--bar", "colorbalance", "--bar-cmp", "A-B", "--bar-max", "2", "--bar-mean", "1.0"])
    for t in (0, 1.25, 1.5, 2.75, 5):
        with tempfile.TemporaryDirectory(prefix="gradekeys-") as d:
            a, b = os.path.join(d, "keyed"), os.path.join(d, "plain")
            os.mkdir(a)
            os.mkdir(b)
            rc |= dump_run(backend, [point(g) for _, g in gs], "pattern:640x360:alpha", a, extra=["--pts", f"3,0.4,{t}"])
            rc |= dump_run(backend, [point(at_time(g, t)) for _, g in gs], "pattern:640x360:alpha", b)
            for i, (name, _) in enumerate(gs):
                bad = [k for k in "ABR" if not same_files(f"{a}/{k}_{i}.rgba", f"{b}/{k}_{i}.rgba")]
                print(("FAIL" if bad else "PASS"), f"{name} at {t} s = its values set as plain numbers", bad or "", flush=True)
                rc |= bool(bad)
    # they do move the picture
    with tempfile.TemporaryDirectory(prefix="gradekeys-") as d:
        for t in (0, 2):
            os.mkdir(f"{d}/{t}")
            rc |= dump_run(backend, [point(g) for _, g in gs], "pattern:640x360:alpha", f"{d}/{t}", extra=["--pts", str(t)])
        for i, (name, _) in enumerate(gs):
            same = same_files(f"{d}/0/B_{i}.rgba", f"{d}/2/B_{i}.rgba")
            print("FAIL" if same else "PASS", f"{name}: different pictures at 0 and 2 s", flush=True)
            rc |= same
    return rc


def main():
    backend = sys.argv[1] if len(sys.argv) > 1 else "gpu"
    what = sys.argv[2] if len(sys.argv) > 2 else "all"
    with tempfile.TemporaryDirectory(prefix="gradegraph-") as d:
        cube = os.path.join(d, "test.cube")
        write_cube(cube)
        rc = 0
        if what in ("graphs", "all"):
            rc |= run_graphs(backend, cube)
            rc |= run_detail_sizes(backend)
        if what in ("fx", "all"):
            rc |= run_fx(backend, cube)
        if what in ("matte", "all"):
            rc |= run_matte(backend, cube)
            rc |= run_matte_where(backend, cube)
            rc |= run_key_where(backend)
        if what == "key":
            rc |= run_key_where(backend)
        if what in ("keys", "all"):
            rc |= run_keys(backend, cube)
        if what in ("compat", "all"):
            rc |= run_compat(backend, cube)
        if what in ("defaults", "all"):
            rc |= run_defaults(backend, cube)
        if what in ("direction", "all"):
            rc |= run_direction(backend)
    print("RESULT", "PASS" if rc == 0 else f"FAIL ({rc})", flush=True)
    return 1 if rc else 0


if __name__ == "__main__":
    sys.exit(main())
