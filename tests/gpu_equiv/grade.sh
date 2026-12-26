#!/bin/bash
# gccgrade (GPU, src/core/gl/gstglgrade.c) vs gcsgrade (CPU twin,
# src/core/cpu/gstcsgrade.c): the colour-grade "corrector" node must compute
# the same thing on both. Build first: tests/gpu_equiv/build.sh
#
#   tests/gpu_equiv/grade.sh [BACKEND] [extra equiv args, e.g. --input cube]
#     BACKEND: gpu (default) | gpu-gles | gpu-nvidia | gpu-mesa | llvmpipe
#
# Path A runs gcsgrade on the frame the GL source chain hands over (RGBA),
# path B gccgrade on the GPU; R is gcsgrade with no GL at all. Bar on A-B:
# RGB max <= 2 of 255, alpha identical; the neutral points (all defaults, and
# an identity curve, the Resolve-style "adjustment controls" hue / lum-mix /
# color-boost / shadows / highlights at their defaults, and lum-mix 0 without
# any per-channel adjustment) must be identical to the input chain (B-N == 0).
# lum-mix defaults to 100 (as in Resolve), so every point with a per-channel
# adjustment and no lum-mix runs with luma compensation; the "lum-mix=0,..."
# points are the old (uncompensated) maths.
# --bar-mean 1.0 instead of the harness default 0.25: values exactly on a
# rounding tie (e.g. offset -0.1 -> x*255 - 25.5) round up on the CPU and,
# after float maths, down on some GPUs - a mean of up to ~0.8 with max 1.
set -e
BACKEND=${1:-gpu}; shift || true
cd "$(dirname "${BASH_SOURCE[0]}")/../.."
P=()
for pt in "" \
  "lift-master=0.1" "lift-r=-0.1,lift-b=0.15" "gain-master=1.5" "gain-r=0.6,gain-g=1.3" \
  "lift-master=0.2,gain-master=0.7" "gamma-master=0.5" "gamma-master=-0.7,gamma-b=0.3" \
  "offset-master=-0.1,offset-g=0.05" "contrast=1.6" "contrast=0.5,pivot=0.2" "contrast=2,pivot=0.7" \
  "saturation=0" "saturation=2" "temperature=0.8" "temperature=-1,tint=0.6" \
  "lift-g=0.05,gamma-r=0.2,gain-b=1.2,offset-r=0.02,contrast=1.3,pivot=0.4,saturation=1.4,temperature=0.3,tint=-0.2" \
  "hue=0,lum-mix=100,color-boost=0,shadows=0,highlights=0" "lum-mix=0" "lum-mix=0,gain-master=1.4,contrast=1.2" \
  "lum-mix=0,gain-r=0.6,gain-g=1.3" "lum-mix=0,lift-g=0.05,gamma-r=0.2,gain-b=1.2,offset-r=0.02,temperature=0.3,tint=-0.2" \
  "hue=30" "hue=-120" "hue=180" "hue=-180,saturation=1.5" \
  "lum-mix=100,gain-r=1.4" "lum-mix=50,lift-b=0.1,gamma-g=0.3,temperature=0.5" \
  "lum-mix=100,gain-master=1.3,gamma-master=0.4,offset-r=0.05,tint=-0.4" \
  "color-boost=100" "color-boost=-100" "color-boost=50,saturation=1.3" \
  "shadows=100" "shadows=-100" "highlights=100" "highlights=-100" "shadows=-50,highlights=50,contrast=1.4" \
  "shadows=60,highlights=-40,hue=20,color-boost=40,lum-mix=80,gain-b=1.2,contrast=1.3" \
  "log-shadow-master=0.2" "log-midtone-master=0.2" "log-highlight-master=0.2" "log-shadow-r=-0.5,log-midtone-g=-0.6,log-highlight-b=-1" \
  "log-shadow-master=2,log-midtone-master=2,log-highlight-r=1,log-low-range=0.7,log-high-range=0.3,gain-r=1.2,saturation=1.3" \
  "clip-high-soft-r=60,clip-high-soft-g=60,clip-high-soft-b=60,gain-master=1.8" \
  "clip-low-r=70,clip-high-g=20,clip-low-soft-b=100,offset-master=-0.1" \
  "clip-low-r=100,clip-high-r=0,clip-low-soft-r=50,clip-high-soft-r=50,clip-high-g=80,clip-high-soft-g=100,clip-low-b=20,clip-low-soft-b=40,contrast=2" \
  "curve-points=m:0,0;0.25,0.18;0.75,0.85;1,1|r:0,0.05;0.5,0.6;1,1|b:0,0;0.4,0.3;1,0.95" \
  "gain-master=1.3,saturation=1.5,curve-points=m:0,0;0.3,0.2;0.7,0.8;1,1" \
  "curve-intensity-master=40,curve-intensity-r=70,curve-intensity-g=0,gain-master=1.4,clip-high-soft-r=50,clip-high-soft-g=30,curve-points=m:0,0.1;0.5,0.7;1,0.9|r:0,0;0.5,0.2;1,1|g:0,1;1,0" \
  "curve-intensity-master=0,curve-intensity-r=0,curve-points=m:0,0.1;0.5,0.7;1,0.9|r:0,0;0.5,0.2;1,1" \
  "curve-points=y:0,0;0.3,0.5;1,1" \
  "mix-r-g=0.4,mix-b-b=0.6" "mix-lum=0,mix-r-g=-0.5,mix-g-b=0.8,mix-b-b=1.6,gain-r=1.2,saturation=1.4" "mix-mono=1" "mix-mono=1,mono-r=0.8,mono-g=-0.3,mono-b=1.2,contrast=1.2" \
  "lift-y=0.1,gamma-y=0.4,gain-y=1.3" "lift-y=-0.1,gain-y=0.7,gain-r=1.3,offset-g=0.1,lum-mix=60,curve-points=m:0,0;0.4,0.5;1,1|r:0,0.1;0.5,0.3;1,1|y:0,0.05;0.5,0.6;1,1" \
  "curve-intensity-master=70,clip-high-soft-r=60,clip-low-g=60,gain-r=1.4,curve-points=m:0,0;0.4,0.3;1,1|r:0,0.05;1,0.9|y:0,0.1;0.5,0.4;1,0.85" \
  "curve-points=m:0,0;1,1" ; do
  # curve-points is a string property: apply_point() does not reset it, so
  # the points that set one come last and the identity curve ends the list.
  P+=(--point "$pt")
done
INPUTS=()
case " $* " in *" --input "*) ;; *) INPUTS=(--input pattern:640x360:alpha --input cube) ;; esac
exec tests/gpu_equiv/run.sh "$BACKEND" --cpu "gcsgrade name=effect0" --gpu "gccgrade name=effect0" --ref \
   "${P[@]}" "${INPUTS[@]}" --bar colorbalance --bar-cmp A-B --bar-max 2 --bar-mean 1.0 \
   --neutral "curve-points=m:0,0;1,1" --neutral "lum-mix=0" \
   --neutral "curve-intensity-master=0,curve-intensity-r=0,curve-points=m:0,0.1;0.5,0.7;1,0.9|r:0,0;0.5,0.2;1,1" "$@"
