#!/usr/bin/env python3
"""gccgradegraph (GPU, src/core/gl/gstglgradegraph.c) vs gcsgradegraph (CPU
twin, src/core/cpu/gstcsgradegraph.c) on a set of grade graphs, and the
backward-compatibility check against the old per-node elements.
Build first: tests/gpu_equiv/build.sh

    tests/gpu_equiv/gradegraph.py [BACKEND] [graphs|compat|all]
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
"""
import json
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
    return g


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
    contrast+saturation+gamma chains (also the 2-node one of test_app_grade)."""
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


def main():
    backend = sys.argv[1] if len(sys.argv) > 1 else "gpu"
    what = sys.argv[2] if len(sys.argv) > 2 else "all"
    with tempfile.TemporaryDirectory(prefix="gradegraph-") as d:
        cube = os.path.join(d, "test.cube")
        write_cube(cube)
        rc = 0
        if what in ("graphs", "all"):
            rc |= run_graphs(backend, cube)
        if what in ("compat", "all"):
            rc |= run_compat(backend, cube)
    print("RESULT", "PASS" if rc == 0 else f"FAIL ({rc})", flush=True)
    return 1 if rc else 0


if __name__ == "__main__":
    sys.exit(main())
