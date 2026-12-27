#!/bin/bash
# Turns the addresses of a crash into function names and source lines.
#
#   scripts/read-crash-report.sh REPORT.zip|LOG.txt [DEBUG_DIR]
#
# DEBUG_DIR (default: build-appimage/debug) has one folder per build, made by
# build_appimage.sh; the folder of the right build is found by the build id in the
# report. The report comes from somebody else: it is only read as text.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ $# -ge 1 ] || { sed -n '2,10p' "$0"; exit 2; }
exec python3 -I - "$1" "${2:-$ROOT/build-appimage/debug}" <<'PY'
import os, re, subprocess, sys, zipfile
report, debug = sys.argv[1:3]
if zipfile.is_zipfile(report):
    z = zipfile.ZipFile(report)
    texts = [(i.filename, z.read(i).decode("utf-8", "replace")) for i in z.infolist() if i.file_size < 50 << 20 and re.search(r"(^|/)(logs/.*\.txt|crash\.log)$", i.filename)]
else:
    texts = [(os.path.basename(report), open(report, errors="replace").read())]
found = 0
for name, text in texts:
    build = None
    lines = text.splitlines()
    for n, line in enumerate(lines):
        m = re.search(r"\bbuild ([0-9a-f]{16,64})\b", line)
        if m: build = m[1]
        if "=== GPU Cine Studio crashed:" not in line: continue
        found += 1
        after = re.search(r"\bbuild ([0-9a-f]{16,64})\b", lines[n + 1]) if n + 1 < len(lines) else None
        if after: build = after[1]
        path = os.path.join(debug, build or "-", "gpu-cine-studio.debug")
        have = os.path.isfile(path)
        print(f"\n{ascii(name)}: {ascii(line.strip('= '))}\nbuild {build}: " + ("debug data found" if have else f"NO debug data ({path})"))
        for frame in lines[n + 1:]:
            if "=== end of backtrace" in frame: break
            m = re.match(r"(.*?)\(([^()]*?)\+0x([0-9a-f]{1,16})\)", frame)
            if not m: continue
            lib, symbol, offset = os.path.basename(m[1]), m[2], int(m[3], 16)
            where = f"{symbol}+0x{m[3]}"
            if have and not symbol and lib.startswith("gpu-cine-studio"):
                # (the address after the call: one byte back is the call itself)
                r = subprocess.run(["addr2line", "-Cfipe", path, hex(offset - 1)], capture_output=True, text=True)
                where = r.stdout.strip() or where
            elif symbol.startswith("_Z"):
                where = subprocess.run(["c++filt", symbol], capture_output=True, text=True).stdout.strip()
            print(f"  {ascii(lib)[1:-1]:28} {where}")
print(f"\n{found} crash(es) in the report")
PY
