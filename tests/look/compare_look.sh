#!/bin/bash
# Does a package (AppImage, .deb) look like the program built here? Opens the same
# pages in both and compares the pictures.
#
#   tests/look/compare_look.sh PACKAGE_PROGRAM [OUT_DIR]
#     PACKAGE_PROGRAM  an .AppImage, an AppDir/AppRun or an installed program
#   GCS_BUILD_DIR      the build to compare with (default build-tests/app)
#
# Writes OUT_DIR/{build,package,diff}/*.png and prints how much of each differs.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PACKAGE="$(readlink -f "${1:?which program?}")"
OUT="${2:-$ROOT/test_results/look}"
BUILD="$(readlink -f "${GCS_BUILD_DIR:-$ROOT/build-tests/app}")"
if grep -q " $OUT/" /proc/mounts; then echo "something is mounted below $OUT" >&2; exit 2; fi
rm -rf "$OUT"; mkdir -p "$OUT"/{build,package,diff,wrap}
# The package brings its own libraries: nothing of ours may leak into it.
printf '#!/bin/bash\nunset LD_LIBRARY_PATH "${!GST_@}"\nexport APPIMAGE_EXTRACT_AND_RUN=1\nexec %q "$@"\n' "$PACKAGE" > "$OUT/wrap/gpu-cine-studio"
chmod +x "$OUT/wrap/gpu-cine-studio"
run() {   # name, build dir, display
    # A session bus of its own, on the invisible display from the start: the file
    # dialog of the desktop portal must open there, not on the user's screen.
    local rt; rt="$(mktemp -d "${TMPDIR:-/tmp}/gcs-look.XXXXXX")"; chmod 700 "$rt"
    # (the portal waits 25 s for a password store that cannot start here)
    mkdir -p "$rt/data/dbus-1/services"
    printf '[D-BUS Service]\nName=org.freedesktop.secrets\nExec=/bin/false\n' > "$rt/data/dbus-1/services/org.freedesktop.secrets.service"
    env -u WAYLAND_DISPLAY -u XAUTHORITY DISPLAY="$3" XDG_RUNTIME_DIR="$rt" XDG_DATA_HOME="$rt/data" PULSE_SERVER="unix:${XDG_RUNTIME_DIR:-/run/user/$UID}/pulse/native" \
    GCS_BUILD_DIR="$2" GCS_TEST_DISPLAY="$3" GCS_SCREENSHOT_DIR="$OUT/$1" GCS_RENDER_EQUIV_OUT="$OUT/run-$1" GCS_GL_TIMELINE=1 PULSE_SINK=gcs_null \
        RE_TEST_SCRIPT="$ROOT/tests/look/pages.py" dbus-run-session -- "$ROOT/tests/render_equiv/run_app.sh" look > "$OUT/$1.log" 2>&1 || { echo "FAIL: $1, see $OUT/$1.log"; tail -5 "$OUT/$1.log"; exit 1; }
    fusermount -u "$rt/doc" 2>/dev/null || true
    grep -q " $rt/" /proc/mounts || rm -rf "$rt"
}
run build "$BUILD" :83 & A=$!
run package "$OUT/wrap" :84 & B=$!
wait $A; wait $B
grep -h "^LOOK" "$OUT/build.log" "$OUT/package.log"
python3 - "$OUT" <<'PY'
import os, sys
import numpy as np
from PIL import Image
out = sys.argv[1]
for name in sorted(os.listdir(out + "/build")):
    a, b = (np.asarray(Image.open(f"{out}/{d}/{name}").convert("RGB")).astype(int) for d in ("build", "package"))
    if a.shape != b.shape:
        print(f"{name:32} another size {a.shape} {b.shape}"); continue
    d = np.abs(a - b).max(axis=2)
    Image.fromarray((255 - np.minimum(d * 4, 255)).astype(np.uint8)).save(f"{out}/diff/{name}")
    ys, xs = np.nonzero(d > 8)
    where = f"  x {xs.min()}-{xs.max()} y {ys.min()}-{ys.max()}" if len(xs) else ""
    print(f"{name:32} {100 * (d > 8).mean():6.2f} % differs, most {d.max()}{where}")
PY
