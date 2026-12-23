# source: headless NVIDIA EGL + project-local GStreamer for the prototype
export GCS_GST_PREFIX="${GCS_GST_PREFIX:?set it to the project-local gstreamer/install}"
export GCS_RENDER_EQUIV_OUT="${NESTED_WORK:?}/reg"; mkdir -p "$GCS_RENDER_EQUIV_OUT"
. "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/../render_equiv/env.sh"
render_equiv_env "${1:-gpu-nvidia}"
