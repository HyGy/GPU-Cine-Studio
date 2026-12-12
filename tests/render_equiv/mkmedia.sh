#!/bin/bash
# Synthetic, SILENT test media for tests/render_equiv (nothing from
# tests/sourceFiles). Usage: mkmedia.sh DIR
#   pic.mp4    testsrc2 640x360 25 fps, bt709 limited, 4 s
#   bars.mp4   smptebars 640x360 25 fps, bt709 limited, 4 s
#   full.mp4   testsrc2 yuvj420p (full range), 4 s
#   rot.mp4    testsrc2 640x360 with a 90 degree display-rotation tag (phone)
#   pic_a.mp4  pic.mp4 + a silent stereo track (for the app's A/V clips)
#   small.mp4  smptebars 320x180 (a clip smaller than the 640x360 project)
#   odd.mp4    smptebars 321x181, 4:4:4 (odd dimensions; wipe_matrix.py --sizes)
set -e
D="$1"; [ -n "$D" ] || { echo "usage: $0 DIR" >&2; exit 2; }
mkdir -p "$D"
X=(-c:v libx264 -preset veryfast -crf 12 -g 25 -bf 0)
T709=(-color_primaries bt709 -color_trc bt709 -colorspace bt709)
mk() { [ -e "$D/$1" ] || ffmpeg -v error -y "${@:2}" "$D/$1"; }
mk pic.mp4  -f lavfi -i testsrc2=size=640x360:rate=25:duration=4 "${X[@]}" -pix_fmt yuv420p "${T709[@]}" -color_range tv
mk bars.mp4 -f lavfi -i smptebars=size=640x360:rate=25:duration=4 "${X[@]}" -pix_fmt yuv420p "${T709[@]}" -color_range tv
mk full.mp4 -f lavfi -i testsrc2=size=640x360:rate=25:duration=4 "${X[@]}" -pix_fmt yuvj420p "${T709[@]}" -color_range pc
mk rot.mp4  -display_rotation 90 -i "$D/pic.mp4" -c copy
mk pic_a.mp4 -i "$D/pic.mp4" -f lavfi -i anullsrc=r=48000:cl=stereo -t 4 -c:v copy -c:a aac -shortest
mk small.mp4 -f lavfi -i smptebars=size=320x180:rate=25:duration=4 "${X[@]}" -pix_fmt yuv420p "${T709[@]}" -color_range tv
mk odd.mp4 -f lavfi -i smptebars=size=321x181:rate=25:duration=4 -c:v libx264 -preset veryfast -crf 12 -g 25 -bf 0 -pix_fmt yuv444p -profile:v high444 "${T709[@]}" -color_range tv
echo "$D"
