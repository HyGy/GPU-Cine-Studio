#!/usr/bin/env python3
"""Makes src/fonts/symbols*.ttf: the signs the interface writes as text (film, lock,
eye ...), cut out of the Noto symbol fonts (SIL Open Font License 1.1). Without
them a system with few fonts shows empty boxes. Run it after using a new sign.

  scripts/make-symbol-font.py [--check]     needs python3-fonttools, fonts-noto-core
"""
import glob
import os
import re
import sys

from fontTools import subset
from fontTools.ttLib import TTFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FROM = [os.path.join("/usr/share/fonts/truetype/noto", n) for n in ("NotoSansSymbols2-Regular.ttf", "NotoSansSymbols-Regular.ttf", "NotoSansMath-Regular.ttf")]
OUT = [os.path.join(ROOT, "src", "fonts", n) for n in ("symbols2.ttf", "symbols.ttf", "symbols-math.ttf")]


def used():
    signs = set()
    for f in glob.glob(ROOT + "/src/ui/**/*.*", recursive=True) + glob.glob(ROOT + "/src/core/**/*.cpp", recursive=True):
        if not f.endswith((".qml", ".js", ".cpp")):
            continue
        for line in open(f, encoding="utf-8"):
            line = re.sub(r"(^|\s)//.*", "", line)
            for s in re.findall(r'"(?:[^"\\]|\\.)*"|\'(?:[^\'\\]|\\.)*\'', line):
                s = re.sub(r"\\u\{([0-9a-fA-F]+)\}", lambda m: chr(int(m[1], 16)), s)
                s = re.sub(r"\\u([0-9a-fA-F]{4})", lambda m: chr(int(m[1], 16)), s)
                s = s.encode("utf-16", "surrogatepass").decode("utf-16", "ignore")
                signs |= {ord(c) for c in s if 0x2190 <= ord(c) < 0x3000 or ord(c) >= 0x1F000}
    return signs


want, last = used(), "--check" in sys.argv
if last:
    have = set().union(*(TTFont(f).getBestCmap() for f in OUT if os.path.exists(f)))
    missing = {c for c in want - have}
    print("missing:", " ".join(f"U+{c:04X} {chr(c)}" for c in sorted(missing)) or "none")
    sys.exit(1 if missing else 0)
os.makedirs(os.path.dirname(OUT[0]), exist_ok=True)
for src, out in zip(FROM, OUT):
    font = TTFont(src)
    part = want & set(font.getBestCmap())
    want -= part
    o = subset.Options()
    o.name_IDs, o.notdef_outline, o.layout_features = ["*"], True, []
    s = subset.Subsetter(o)
    s.populate(unicodes=part)
    s.subset(font)
    font.save(out)
    print(os.path.basename(out), len(part), "signs", os.path.getsize(out), "bytes")
print("in none of the fonts:", " ".join(f"U+{c:04X} {chr(c)}" for c in sorted(want)) or "-")
