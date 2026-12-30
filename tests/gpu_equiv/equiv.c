/*
 * GPU effect equivalence harness (tests/gpu_equiv/equiv.c).
 *
 * Feeds the same frame (RGBA, or a decoded frame in a native YUV format)
 * through up to four pipelines and compares the RGBA outputs per channel:
 *
 *   A (today's GL-mode preview for a CPU-only effect: GES' GL source chain
 *      glupload ! glcolorconvert, then ClipEffects.cpp's
 *      "gldownload ! <cpu> ! glupload" wrapping):
 *      appsrc ! glupload ! glcolorconvert ! gldownload ! RGBA ! <cpu>
 *        ! glupload ! glcolorconvert ! gldownload ! RGBA ! appsink
 *   B (GL-mode preview with a GPU chain):
 *      appsrc ! glupload ! glcolorconvert ! <gpu> ! glcolorconvert
 *        ! gldownload ! RGBA ! appsink
 *   C (export: RenderEngine runs the timeline with GL mode off, the effect
 *      gets the decoder's native format - NV12 for H.264 measured live
 *      2026-12-10, RGB for a PNG - and the mixer converts to RGBA):
 *      appsrc ! <export> ! videoconvert ! RGBA ! appsink
 *   R (sanity reference, no GL at all):
 *      appsrc ! <cpu> ! videoconvert ! RGBA ! appsink
 *
 *   E (export effect, but converted to RGBA by the GL converter, so the
 *      conversion differences cancel against B and B-E isolates the effect):
 *      appsrc ! <export> ! glupload ! glcolorconvert ! gldownload ! RGBA
 *   N (neutral baseline, no effect: the GPU chain's own colour conversions):
 *      appsrc ! glupload ! glcolorconvert ! glcolorconvert ! gldownload
 *
 * Comparisons printed (A-E: today's wrapped preview vs the CPU effect on the
 * native frame, GL-converted): A-B, A-R, A-C (today's preview vs export), B-C (GPU
 * preview vs export), B-E (GPU preview vs the CPU effect on the native frame,
 * same colour converter), B-N (GPU chain vs the same chain without the effect).
 * --bar applies to ONE of A-B..B-C (--bar-cmp, default A-B); B-N is only
 * checked (with --bar) at neutral points, where it must be identical in every
 * channel: a neutral effect must not change a single value.
 *
 * The element whose properties are swept must be named "effect0" in both
 * <cpu> and <gpu> (same convention as ClipEffects' registry). Keyframes
 * (--kf) attach the same linear GstInterpolationControlSource to effect0 in
 * every pipeline; appsrc runs a TIME segment starting at 0, so stream time
 * == PTS here.
 *
 * Build/run only through tests/gpu_equiv/build.sh and run.sh: they use the
 * project-local GStreamer (gstreamer/install), never the system one.
 *
 * Usage (see run.sh for real examples):
 *   equiv [--cpu DESC] [--gpu DESC] [--export DESC] [--ref]
 *         [--input cube|pattern:WxH[:alpha]|file:PATH[:N[:FORMAT]]]...
 *         [--sweep colorbalance|colorbalance-lite|gamma] [--point "k=v,k=v"]...
 *         [--kf "prop=t:v;t:v"] [--pts "0,1.5,3,1,4"] [--bar colorbalance|gamma|none]
 *         [--bar-cmp A-B|A-R|A-C|B-C|B-E] [--bar-max N] [--bar-mean X] [--bar-p999 N] [--auto-cs]
 *
 * Output: one line per (input, point, pts, comparison) with per-channel
 * max / mean abs / 99.9th percentile abs diff and the worst pixel, then a
 * summary. Exit status 0 = every compared point within the bar (or no bar),
 * 1 = some point failed the bar, 2 = harness/pipeline error.
 */

#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <gst/controller/gstinterpolationcontrolsource.h>
#include <gst/controller/gstdirectcontrolbinding.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gstgllut3d.h"
#include "gstglcurves.h"
#include "gstglbrightcontrast.h"
#include "gstglchroma.h"
#include "gstglbalance.h"
#include "gstglgamma.h"
#include "gstgloverlay.h"
#include "gstglgrade.h"
#include "gstcsgrade.h"
#include "gstglgradegraph.h"
#include "gstcsgradegraph.h"

/* ------------------------------------------------------------------ input */

typedef struct
{
  int w, h;
  guint8 *rgba;                 /* tightly packed RGBA, NULL for YUV inputs */
  GstBuffer *buf;               /* the frame as pushed (copied per push) */
  GstCaps *caps;
  char name[256];
} Image;

static void
image_finish_rgba (Image * im)
{
  gsize size = (gsize) im->w * im->h * 4;
  im->buf = gst_buffer_new_memdup (im->rgba, size);
  im->caps = gst_caps_new_simple ("video/x-raw", "format", G_TYPE_STRING,
      "RGBA", "width", G_TYPE_INT, im->w, "height", G_TYPE_INT, im->h,
      "framerate", GST_TYPE_FRACTION, 25, 1, NULL);
}

/* Every 24-bit RGB value exactly once: 4096x4096, r = x&255,
 * g = (y&15)<<4 | x>>8, b = y>>4. Alpha 255. */
static Image
make_cube (void)
{
  Image im = { .w = 4096, .h = 4096, .name = "cube4096" };
  im.rgba = g_malloc ((gsize) im.w * im.h * 4);
  for (int y = 0; y < im.h; y++) {
    for (int x = 0; x < im.w; x++) {
      guint32 idx = (guint32) y * 4096u + (guint32) x;
      guint8 *p = im.rgba + ((gsize) y * im.w + x) * 4;
      p[0] = idx & 255;
      p[1] = (idx >> 8) & 255;
      p[2] = (idx >> 16) & 255;
      p[3] = 255;
    }
  }
  return im;
}

/* Deterministic pseudo-random RGB; alpha = horizontal 0..255 ramp if
 * alpha_ramp, else 255. */
static Image
make_pattern (int w, int h, gboolean alpha_ramp)
{
  Image im = { .w = w, .h = h };
  guint32 s = 0x12345678u;
  g_snprintf (im.name, sizeof (im.name), "pattern%dx%d%s", w, h,
      alpha_ramp ? "-alpha" : "");
  im.rgba = g_malloc ((gsize) w * h * 4);
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      guint8 *p = im.rgba + ((gsize) y * w + x) * 4;
      for (int c = 0; c < 3; c++) {
        s = s * 1664525u + 1013904223u;
        p[c] = s >> 24;
      }
      p[3] = alpha_ramp ? (guint8) (w > 1 ? (x * 255 + (w - 1) / 2) / (w - 1) :
          255) : 255;
    }
  }
  return im;
}

/* Frame N of a media file, decoded and converted (videoconvert) to FORMAT
 * on the CPU. A 4:2:0 decoder output to NV12 is a lossless repack. */
static gboolean
load_frame (const char *path, int n, const char *format, Image * out)
{
  gchar *desc = g_strdup_printf ("filesrc location=\"%s\" ! decodebin ! "
      "videoconvert ! video/x-raw,format=%s ! appsink name=sink sync=false",
      path, format);
  GError *err = NULL;
  GstElement *pipe = gst_parse_launch (desc, &err);
  g_free (desc);
  if (!pipe) {
    g_printerr ("load_frame: %s\n", err ? err->message : "?");
    g_clear_error (&err);
    return FALSE;
  }
  GstElement *sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  GstSample *sample = NULL;
  for (int i = 0; i <= n; i++) {
    if (sample)
      gst_sample_unref (sample);
    sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 20 * GST_SECOND);
    if (!sample)
      break;
  }
  gboolean ok = FALSE;
  if (sample) {
    GstVideoInfo info;
    GstVideoFrame f;
    if (gst_video_info_from_caps (&info, gst_sample_get_caps (sample)) &&
        gst_video_frame_map (&f, &info, gst_sample_get_buffer (sample),
            GST_MAP_READ)) {
      out->w = GST_VIDEO_INFO_WIDTH (&info);
      out->h = GST_VIDEO_INFO_HEIGHT (&info);
      if (GST_VIDEO_INFO_FORMAT (&info) == GST_VIDEO_FORMAT_RGBA) {
        out->rgba = g_malloc ((gsize) out->w * out->h * 4);
        for (int y = 0; y < out->h; y++)
          memcpy (out->rgba + (gsize) y * out->w * 4,
              (guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&f, 0) +
              (gsize) y * GST_VIDEO_FRAME_PLANE_STRIDE (&f, 0), out->w * 4);
      }
      gst_video_frame_unmap (&f);
      out->buf = gst_buffer_copy_deep (gst_sample_get_buffer (sample));
      out->caps = gst_caps_copy (gst_sample_get_caps (sample));
      gchar *base = g_path_get_basename (path);
      g_snprintf (out->name, sizeof (out->name), "%s#%d/%s", base, n, format);
      g_free (base);
      gchar *cs = gst_caps_to_string (out->caps);
      g_printerr ("input %s caps: %s\n", out->name, cs);
      g_free (cs);
      ok = TRUE;
    }
    gst_sample_unref (sample);
  }
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  if (!ok)
    g_printerr ("load_frame: could not get frame %d of %s\n", n, path);
  return ok;
}

static gboolean
parse_input (const char *spec, Image * out)
{
  memset (out, 0, sizeof (*out));
  if (g_strcmp0 (spec, "cube") == 0) {
    *out = make_cube ();
    image_finish_rgba (out);
    return TRUE;
  }
  if (g_str_has_prefix (spec, "pattern:")) {
    int w = 0, h = 0;
    gboolean alpha = strstr (spec, ":alpha") != NULL;
    if (sscanf (spec + 8, "%dx%d", &w, &h) != 2 || w < 1 || h < 1)
      return FALSE;
    *out = make_pattern (w, h, alpha);
    image_finish_rgba (out);
    return TRUE;
  }
  if (g_str_has_prefix (spec, "file:")) {
    gchar **parts = g_strsplit (spec + 5, ":", 3);
    int n = parts[1] ? atoi (parts[1]) : 0;
    gboolean ok = load_frame (parts[0], n, parts[1] && parts[2] ? parts[2] :
        "RGBA", out);
    g_strfreev (parts);
    return ok;
  }
  return FALSE;
}

/* --------------------------------------------------------------- pipelines */

typedef struct
{
  const char *label;
  GstElement *pipe, *src, *sink, *effect;
} Path;

static gboolean
bus_error (GstElement * pipe)
{
  GstBus *bus = gst_element_get_bus (pipe);
  GstMessage *m;
  gboolean had = FALSE;
  while ((m = gst_bus_pop_filtered (bus, GST_MESSAGE_ERROR))) {
    GError *e = NULL;
    gchar *dbg = NULL;
    gst_message_parse_error (m, &e, &dbg);
    g_printerr ("pipeline error from %s: %s (%s)\n",
        GST_OBJECT_NAME (GST_MESSAGE_SRC (m)), e->message, dbg ? dbg : "");
    g_clear_error (&e);
    g_free (dbg);
    gst_message_unref (m);
    had = TRUE;
  }
  gst_object_unref (bus);
  return had;
}

static gboolean
path_open (Path * p, const char *label, const char *chain, const Image * im)
{
  gchar *desc = g_strdup_printf ("appsrc name=src format=time ! %s ! "
      "video/x-raw,format=RGBA ! appsink name=sink sync=false", chain);
  GError *err = NULL;
  memset (p, 0, sizeof (*p));
  p->label = label;
  p->pipe = gst_parse_launch (desc, &err);
  if (!p->pipe) {
    g_printerr ("%s: cannot build '%s': %s\n", label, desc,
        err ? err->message : "?");
    g_clear_error (&err);
    g_free (desc);
    return FALSE;
  }
  g_free (desc);
  p->src = gst_bin_get_by_name (GST_BIN (p->pipe), "src");
  g_object_set (p->src, "caps", im->caps, NULL);
  p->sink = gst_bin_get_by_name (GST_BIN (p->pipe), "sink");
  p->effect = gst_bin_get_by_name (GST_BIN (p->pipe), "effect0");
  if (!p->effect && strcmp (label, "N") != 0) {
    g_printerr ("%s: no element named effect0 in '%s'\n", label, chain);
    return FALSE;
  }
  if (gst_element_set_state (p->pipe,
          GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
    bus_error (p->pipe);
    g_printerr ("%s: cannot go to PLAYING\n", label);
    return FALSE;
  }
  return TRUE;
}

static void
path_close (Path * p)
{
  if (!p->pipe)
    return;
  gst_element_set_state (p->pipe, GST_STATE_NULL);
  g_clear_object (&p->src);
  g_clear_object (&p->sink);
  g_clear_object (&p->effect);
  g_clear_object (&p->pipe);
}

static GstSample *
path_run (Path * p, const Image * im, GstClockTime pts)
{
  GstBuffer *buf = gst_buffer_copy_deep (im->buf);
  GST_BUFFER_PTS (buf) = pts;
  GST_BUFFER_DURATION (buf) = GST_SECOND / 25;
  if (gst_app_src_push_buffer (GST_APP_SRC (p->src), buf) != GST_FLOW_OK) {
    bus_error (p->pipe);
    g_printerr ("%s: push failed\n", p->label);
    return NULL;
  }
  GstSample *s = gst_app_sink_try_pull_sample (GST_APP_SINK (p->sink),
      60 * GST_SECOND);
  if (!s) {
    bus_error (p->pipe);
    g_printerr ("%s: no output frame\n", p->label);
  }
  return s;
}

/* "k=v,k=v" -> {"k=v","k=v"}; a comma-separated piece without '=' belongs
 * to the previous value (curve-points strings contain commas). */
static gchar **
split_point (const char *point)
{
  gchar **raw = g_strsplit (point, ",", -1);
  GPtrArray *out = g_ptr_array_new ();
  for (gchar ** r = raw; *r; r++) {
    if (out->len && !strchr (*r, '=')) {
      gchar *prev = g_ptr_array_index (out, out->len - 1);
      out->pdata[out->len - 1] = g_strconcat (prev, ",", *r, NULL);
      g_free (prev);
    } else {
      g_ptr_array_add (out, g_strdup (*r));
    }
  }
  g_strfreev (raw);
  g_ptr_array_add (out, NULL);
  return (gchar **) g_ptr_array_free (out, FALSE);
}

/* Resets every writable numeric/bool property effect0's own class defines
 * to its default, then applies "k=v,k=v". */
static gboolean
apply_point (GstElement * effect, const char *point)
{
  guint n = 0;
  GParamSpec **ps = g_object_class_list_properties (G_OBJECT_GET_CLASS (effect),
      &n);
  for (guint i = 0; i < n; i++) {
    GParamSpec *s = ps[i];
    if (s->owner_type != G_OBJECT_TYPE (effect))
      continue;
    if (!(s->flags & G_PARAM_WRITABLE) || (s->flags & G_PARAM_CONSTRUCT_ONLY))
      continue;
    GType t = G_TYPE_FUNDAMENTAL (s->value_type);
    if (t != G_TYPE_DOUBLE && t != G_TYPE_FLOAT && t != G_TYPE_INT
        && t != G_TYPE_UINT && t != G_TYPE_BOOLEAN)
      continue;
    GValue v = G_VALUE_INIT;
    g_value_init (&v, s->value_type);
    g_param_value_set_default (s, &v);
    g_object_set_property (G_OBJECT (effect), s->name, &v);
    g_value_unset (&v);
  }
  g_free (ps);
  if (!point || !*point)
    return TRUE;
  gchar **kvs = split_point (point);
  gboolean ok = TRUE;
  for (gchar ** kv = kvs; *kv; kv++) {
    gchar **pair = g_strsplit (*kv, "=", 2);
    if (!pair[0] || !pair[1]) {
      ok = FALSE;
    } else if (!g_object_class_find_property (G_OBJECT_GET_CLASS (effect),
            pair[0])) {
      g_printerr ("%s has no property %s\n", GST_OBJECT_NAME (effect), pair[0]);
      ok = FALSE;
    } else {
      gst_util_set_object_arg (G_OBJECT (effect), pair[0], pair[1]);
    }
    g_strfreev (pair);
  }
  g_strfreev (kvs);
  return ok;
}

/* "prop=t:v;t:v" (t in seconds) -> linear control binding on effect0. */
static gboolean
attach_kf (GstElement * effect, const char *spec)
{
  gchar **pv = g_strsplit (spec, "=", 2);
  if (!pv[0] || !pv[1]) {
    g_strfreev (pv);
    return FALSE;
  }
  GstControlSource *cs = gst_interpolation_control_source_new ();
  g_object_set (cs, "mode", GST_INTERPOLATION_MODE_LINEAR, NULL);
  gchar **pts = g_strsplit (pv[1], ";", -1);
  for (gchar ** p = pts; *p; p++) {
    double t, v;
    if (sscanf (*p, "%lf:%lf", &t, &v) == 2)
      gst_timed_value_control_source_set (GST_TIMED_VALUE_CONTROL_SOURCE (cs),
          (GstClockTime) llround (t * GST_SECOND), v);
  }
  g_strfreev (pts);
  gboolean ok = gst_object_add_control_binding (GST_OBJECT (effect),
      gst_direct_control_binding_new_absolute (GST_OBJECT (effect), pv[0], cs));
  gst_object_unref (cs);
  g_strfreev (pv);
  return ok;
}

/* ------------------------------------------------------------- comparison */

typedef struct
{
  int max[4];
  double mean[4];
  double bias[4];               /* mean signed difference first - second */
  int p999[4];
  int wx, wy, wdiff;
  guint64 over2;                /* pixels with any RGB channel off by > 2 */
  guint8 win[4], wa[4], wb[4];
} Stats;

/* --seen: colours count as much as their pixel is opaque, alpha may be off by 1 */
static gboolean seen = FALSE;

static inline int
shown (const guint8 * p, int c)
{
  return seen && c < 3 ? (p[c] * p[3] + 127) / 255 : p[c];
}

static gboolean
compare (GstSample * sa, GstSample * sb, const Image * in, Stats * st)
{
  GstVideoInfo ia, ib;
  GstVideoFrame fa, fb;
  memset (st, 0, sizeof (*st));
  st->wdiff = -1;
  if (!gst_video_info_from_caps (&ia, gst_sample_get_caps (sa)) ||
      !gst_video_info_from_caps (&ib, gst_sample_get_caps (sb)))
    return FALSE;
  if (GST_VIDEO_INFO_FORMAT (&ia) != GST_VIDEO_FORMAT_RGBA ||
      GST_VIDEO_INFO_FORMAT (&ib) != GST_VIDEO_FORMAT_RGBA ||
      GST_VIDEO_INFO_WIDTH (&ia) != in->w || GST_VIDEO_INFO_HEIGHT (&ia) != in->h
      || GST_VIDEO_INFO_WIDTH (&ib) != in->w
      || GST_VIDEO_INFO_HEIGHT (&ib) != in->h) {
    g_printerr ("output caps mismatch\n");
    return FALSE;
  }
  if (!gst_video_frame_map (&fa, &ia, gst_sample_get_buffer (sa), GST_MAP_READ))
    return FALSE;
  if (!gst_video_frame_map (&fb, &ib, gst_sample_get_buffer (sb), GST_MAP_READ)) {
    gst_video_frame_unmap (&fa);
    return FALSE;
  }
  guint64 hist[4][256];
  guint64 sum[4] = { 0 };
  gint64 ssum[4] = { 0 };
  memset (hist, 0, sizeof (hist));
  for (int y = 0; y < in->h; y++) {
    const guint8 *ra = (guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&fa, 0) +
        (gsize) y * GST_VIDEO_FRAME_PLANE_STRIDE (&fa, 0);
    const guint8 *rb = (guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&fb, 0) +
        (gsize) y * GST_VIDEO_FRAME_PLANE_STRIDE (&fb, 0);
    for (int x = 0; x < in->w; x++) {
      int worst = 0;
      for (int c = 0; c < 4; c++) {
        int sd = shown (ra + x * 4, c) - shown (rb + x * 4, c);
        int d = abs (sd);
        ssum[c] += sd;
        hist[c][d]++;
        sum[c] += d;
        if (d > st->max[c])
          st->max[c] = d;
        if (d > worst)
          worst = d;
      }
      {
        int w3 = 0;
        for (int c = 0; c < 3; c++)
          w3 = MAX (w3, abs (shown (ra + x * 4, c) - shown (rb + x * 4, c)));
        if (w3 > 2)
          st->over2++;
      }
      if (worst > st->wdiff) {
        st->wdiff = worst;
        st->wx = x;
        st->wy = y;
        if (in->rgba)
          memcpy (st->win, in->rgba + ((gsize) y * in->w + x) * 4, 4);
        memcpy (st->wa, ra + x * 4, 4);
        memcpy (st->wb, rb + x * 4, 4);
      }
    }
  }
  guint64 npix = (guint64) in->w * in->h;
  for (int c = 0; c < 4; c++) {
    st->mean[c] = (double) sum[c] / (double) npix;
    st->bias[c] = (double) ssum[c] / (double) npix;
    guint64 acc = 0, lim = (guint64) ceil (npix * 0.999);
    for (int d = 0; d < 256; d++) {
      acc += hist[c][d];
      if (acc >= lim) {
        st->p999[c] = d;
        break;
      }
    }
  }
  gst_video_frame_unmap (&fa);
  gst_video_frame_unmap (&fb);
  return TRUE;
}

typedef enum
{ BAR_NONE, BAR_COLOR } Bar;

static double bar_mean = 0.25; /* RGB mean abs diff limit */
static int bar_max = 2;         /* RGB max abs diff limit */
static int bar_p999 = -1;       /* >=0: RGB p99.9 <= N replaces the max<=2 test */

/* colorbalance/gamma bar (plan step 3): RGB max<=2, mean<=0.25, alpha
 * identical; a neutral point must be identical in every channel. */
static gboolean
passes (const Stats * st, Bar bar, gboolean neutral)
{
  if (bar == BAR_NONE)
    return TRUE;
  if (st->max[3] > (seen && !neutral ? 1 : 0))
    return FALSE;
  if (neutral)
    return st->max[0] == 0 && st->max[1] == 0 && st->max[2] == 0;
  for (int c = 0; c < 3; c++)
    if ((bar_p999 >= 0 ? st->p999[c] > bar_p999 : st->max[c] > bar_max)
        || st->mean[c] > bar_mean)
      return FALSE;
  return TRUE;
}

/* ----------------------------------------------------------------- sweeps */

static void
add_param_sweep (GPtrArray * pts, const char *name, double min, double max,
    double neutral)
{
  double vals[64];
  int n = 0;
  vals[n++] = min;
  vals[n++] = min + 0.01;
  for (double v = min + 0.25; v < max - 1e-9; v += 0.25)
    vals[n++] = v;
  vals[n++] = neutral - 0.01;
  vals[n++] = neutral + 0.01;
  vals[n++] = max;
  for (int i = 0; i < n; i++) {
    gboolean dup = FALSE;
    if (vals[i] < min - 1e-9 || vals[i] > max + 1e-9)
      continue;
    for (int j = 0; j < i; j++)
      if (fabs (vals[i] - vals[j]) < 1e-9)
        dup = TRUE;
    if (!dup)
      g_ptr_array_add (pts, g_strdup_printf ("%s=%.4g", name, vals[i]));
  }
}

static void
sweep_points (const char *which, GPtrArray * pts)
{
  if (g_strcmp0 (which, "colorbalance") == 0) {
    g_ptr_array_add (pts, g_strdup (""));       /* neutral */
    add_param_sweep (pts, "brightness", -1, 1, 0);
    add_param_sweep (pts, "contrast", 0, 2, 1);
    add_param_sweep (pts, "hue", -1, 1, 0);
    add_param_sweep (pts, "saturation", 0, 2, 1);
    const double cs[] = { 0, 2 }, ss[] = { 0, 2 }, hs[] = { -1, -0.5, 0.5, 1 },
        bs[] = { -1, -0.3, 0.3, 1 };
    for (int a = 0; a < 2; a++)
      for (int b = 0; b < 2; b++)
        for (int c = 0; c < 4; c++)
          for (int d = 0; d < 4; d++)
            g_ptr_array_add (pts, g_strdup_printf ("contrast=%g,saturation=%g,"
                    "hue=%g,brightness=%g", cs[a], ss[b], hs[c], bs[d]));
  } else if (g_strcmp0 (which, "colorbalance-lite") == 0) {
    /* ~30 points: neutral, each parameter at both ends and next to neutral,
     * a few combinations (the full sweep takes minutes on 16M-pixel inputs) */
    g_ptr_array_add (pts, g_strdup (""));
    const double br[] = { -1, -0.3, 0.01, 0.3, 1 }, ct[] = { 0, 0.5, 0.99, 1.5, 2 },
        hu[] = { -1, -0.5, -0.01, 0.01, 0.5, 1 }, sa[] = { 0, 0.5, 0.99, 1.01, 1.5, 2 };
    for (guint i = 0; i < G_N_ELEMENTS (br); i++)
      g_ptr_array_add (pts, g_strdup_printf ("brightness=%g", br[i]));
    for (guint i = 0; i < G_N_ELEMENTS (ct); i++)
      g_ptr_array_add (pts, g_strdup_printf ("contrast=%g", ct[i]));
    for (guint i = 0; i < G_N_ELEMENTS (hu); i++)
      g_ptr_array_add (pts, g_strdup_printf ("hue=%g", hu[i]));
    for (guint i = 0; i < G_N_ELEMENTS (sa); i++)
      g_ptr_array_add (pts, g_strdup_printf ("saturation=%g", sa[i]));
    g_ptr_array_add (pts, g_strdup ("contrast=1.5,saturation=1.4,hue=0.2,brightness=-0.1"));
    g_ptr_array_add (pts, g_strdup ("contrast=0.6,saturation=0.5,hue=-0.7,brightness=0.3"));
    g_ptr_array_add (pts, g_strdup ("contrast=2,saturation=2,hue=1,brightness=1"));
    g_ptr_array_add (pts, g_strdup ("contrast=0,saturation=0,hue=0.5,brightness=-1"));
  } else if (g_strcmp0 (which, "gamma") == 0) {
    const double gs[] = { 0.01, 0.1, 0.3, 0.5, 0.7, 0.99, 1, 1.01, 1.4, 2, 2.2, 5, 10 };
    for (guint i = 0; i < G_N_ELEMENTS (gs); i++)
      g_ptr_array_add (pts, g_strdup_printf ("gamma=%g", gs[i]));
  } else {
    g_printerr ("unknown sweep %s\n", which);
    exit (2);
  }
}

/* --neutral POINT: points that are neutral although they are not property
 * defaults (e.g. "alpha=0" for an overlay). */
static gchar **neutral_points;

/* A point is neutral when every k=v sets the property's default. A string
 * property (location) never counts as the default. */
static gboolean
is_neutral (GstElement * effect, const char *point)
{
  if (!point || !*point)
    return TRUE;
  for (gchar ** n = neutral_points; n && *n; n++)
    if (g_strcmp0 (*n, point) == 0)
      return TRUE;
  gboolean neutral = TRUE;
  gchar **kvs = split_point (point);
  for (gchar ** kv = kvs; *kv && neutral; kv++) {
    gchar **pair = g_strsplit (*kv, "=", 2);
    GParamSpec *s = pair[0] ? g_object_class_find_property (G_OBJECT_GET_CLASS
        (effect), pair[0]) : NULL;
    if (!s || !pair[1] || G_TYPE_FUNDAMENTAL (s->value_type) == G_TYPE_STRING) {
      neutral = FALSE;
    } else {
      GValue v = G_VALUE_INIT;
      g_value_init (&v, s->value_type);
      g_param_value_set_default (s, &v);
      gchar *def = g_strdup_value_contents (&v);
      neutral = fabs (g_ascii_strtod (def, NULL) - g_ascii_strtod (pair[1],
              NULL)) < 1e-9;
      g_free (def);
      g_value_unset (&v);
    }
    g_strfreev (pair);
  }
  g_strfreev (kvs);
  return neutral;
}

/* ------------------------------------------------------------------- main */

static const char *kf_label;   /* --kf spec, shown for an empty point */

static void
print_line (const char *cmp, const Image * in, const char *point, double t,
    const Stats * st, gboolean ok, Bar bar)
{
  static const char ch[] = "RGBA";
  printf ("%-3s %-22s %-48s t=%-5.2f", cmp, in->name, (point && *point) ? point
      : kf_label ? kf_label : "(neutral)", t);
  for (int c = 0; c < 4; c++)
    printf (" | %c max %3d mean %6.3f bias %+6.3f p99.9 %3d", ch[c],
        st->max[c], st->mean[c], st->bias[c], st->p999[c]);
  printf (" | n>2 %" G_GUINT64_FORMAT " | worst (%d,%d) in=%d,%d,%d,%d a=%d,%d,%d,%d b=%d,%d,%d,%d",
      st->over2, st->wx, st->wy, st->win[0], st->win[1], st->win[2], st->win[3],
      st->wa[0], st->wa[1], st->wa[2], st->wa[3], st->wb[0], st->wb[1],
      st->wb[2], st->wb[3]);
  printf (" | %s\n", bar == BAR_NONE ? "-" : ok ? "PASS" : "FAIL");
  fflush (stdout);
}

int
main (int argc, char **argv)
{
  gchar *cpu = NULL, *gpu = NULL, *exp_desc = NULL, *sweep = NULL, *kf = NULL,
      *pts_s = NULL, *bar_s = NULL, *bar_cmp_s = NULL;
  gboolean auto_cs = FALSE;
  gchar **inputs = NULL, **points = NULL;
  gboolean ref = FALSE;
  GOptionEntry entries[] = {
    {"cpu", 0, 0, G_OPTION_ARG_STRING, &cpu, "CPU effect (effect0 inside): path A (preview, wrapped)", "DESC"},
    {"gpu", 0, 0, G_OPTION_ARG_STRING, &gpu, "GPU chain (effect0 inside): path B (preview, GPU)", "DESC"},
    {"export", 0, 0, G_OPTION_ARG_STRING, &exp_desc, "export chain (effect0 inside): path C", "DESC"},
    {"ref", 0, 0, G_OPTION_ARG_NONE, &ref, "path R: <cpu> with no GL at all (sanity)", NULL},
    {"input", 0, 0, G_OPTION_ARG_STRING_ARRAY, &inputs, "cube | pattern:WxH[:alpha] | file:PATH[:N[:FORMAT]]", "SPEC"},
    {"sweep", 0, 0, G_OPTION_ARG_STRING, &sweep, "built-in sweep: colorbalance | gamma", "NAME"},
    {"point", 0, 0, G_OPTION_ARG_STRING_ARRAY, &points, "extra parameter point k=v,k=v", "P"},
    {"neutral", 0, 0, G_OPTION_ARG_STRING_ARRAY, &neutral_points, "point string to treat as neutral (must equal the input exactly)", "P"},
    {"kf", 0, 0, G_OPTION_ARG_STRING, &kf, "keyframes prop=t:v;t:v on effect0", "SPEC"},
    {"pts", 0, 0, G_OPTION_ARG_STRING, &pts_s, "frame PTS list in seconds (default 0)", "LIST"},
    {"bar", 0, 0, G_OPTION_ARG_STRING, &bar_s, "acceptance bar: colorbalance | gamma | none", "NAME"},
    {"bar-cmp", 0, 0, G_OPTION_ARG_STRING, &bar_cmp_s, "comparison the bar applies to: A-B (default) | A-R | A-C | B-C | B-E", "CMP"},
    {"bar-mean", 0, 0, G_OPTION_ARG_DOUBLE, &bar_mean, "bar: RGB mean abs diff limit (default 0.25)", "X"},
    {"seen", 0, 0, G_OPTION_ARG_NONE, &seen, "compare colours times alpha, alpha itself may be off by 1", NULL},
    {"bar-max", 0, 0, G_OPTION_ARG_INT, &bar_max, "bar: RGB max abs diff limit (default 2)", "N"},
    {"bar-p999", 0, 0, G_OPTION_ARG_INT, &bar_p999, "bar: RGB p99.9 <= N instead of max <= 2 (real footage)", "N"},
    {"auto-cs", 0, 0, G_OPTION_ARG_NONE, &auto_cs, "set effect0's source-colorimetry from the input's caps (like ClipEffects)", NULL},
    {NULL}
  };
  GError *err = NULL;
  GOptionContext *ctx = g_option_context_new ("- GPU effect equivalence harness");
  g_option_context_add_main_entries (ctx, entries, NULL);
  g_option_context_add_group (ctx, gst_init_get_option_group ());
  if (!g_option_context_parse (ctx, &argc, &argv, &err)) {
    g_printerr ("%s\n", err->message);
    return 2;
  }
  g_option_context_free (ctx);
  if (ref && !cpu) {
    g_printerr ("--ref needs --cpu\n");
    return 2;
  }
  if ((cpu != NULL) + (gpu != NULL) + (exp_desc != NULL) + (ref ? 1 : 0) < 2) {
    g_printerr ("need at least two of --cpu / --gpu / --export / --ref\n");
    return 2;
  }
  gst_gl_lut3d_register ();
  gst_gl_curves_register ();
  gst_gl_bright_contrast_register ();
  gst_gl_chroma_register ();
  gst_gl_balance_register ();
  gst_gl_gamma_register ();
  gst_gl_overlay_register ();
  gst_gl_grade_register ();
  gst_cs_grade_register ();
  gst_gl_grade_graph_register ();
  gst_cs_grade_graph_register ();

  kf_label = kf;
  Bar bar = (bar_s && g_strcmp0 (bar_s, "none") != 0) ? BAR_COLOR : BAR_NONE;

  GPtrArray *pts = g_ptr_array_new_with_free_func (g_free);
  if (sweep)
    sweep_points (sweep, pts);
  for (gchar ** p = points; p && *p; p++)
    g_ptr_array_add (pts, g_strdup (*p));
  if (pts->len == 0)
    g_ptr_array_add (pts, g_strdup (""));

  GArray *times = g_array_new (FALSE, FALSE, sizeof (double));
  if (pts_s) {
    gchar **ts = g_strsplit (pts_s, ",", -1);
    for (gchar ** t = ts; *t; t++) {
      double v = g_ascii_strtod (*t, NULL);
      g_array_append_val (times, v);
    }
    g_strfreev (ts);
  } else {
    double z = 0;
    g_array_append_val (times, z);
  }

  enum
  { PA, PB, PC, PR, PN, PE, NPATHS };
  gchar *chains[NPATHS] = { NULL };
  static const char *labels[NPATHS] = { "A", "B", "C", "R", "N", "E" };
  if (cpu)
    chains[PA] = g_strdup_printf ("glupload ! glcolorconvert ! gldownload ! "
        "video/x-raw,format=RGBA ! %s ! glupload ! glcolorconvert ! gldownload",
        cpu);
  if (gpu)
    chains[PB] = g_strdup_printf ("glupload ! glcolorconvert ! %s ! "
        "glcolorconvert ! gldownload", gpu);
  if (exp_desc)
    chains[PC] = g_strdup_printf ("%s ! videoconvert", exp_desc);
  if (ref)
    chains[PR] = g_strdup_printf ("%s ! videoconvert", cpu);
  if (exp_desc && (gpu || cpu))
    chains[PE] = g_strdup_printf ("%s ! glupload ! glcolorconvert ! gldownload",
        exp_desc);
  if (gpu)
    chains[PN] = g_strdup ("glupload ! glcolorconvert ! glcolorconvert ! "
        "gldownload");
  /* {first, second, bar applies} */
  static const int cmps[][2] = { {PA, PB}, {PA, PR}, {PA, PC}, {PB, PC}, {PB, PE}, {PA, PE}, {PB, PN} };
  static const char *cmp_names[] = { "A-B", "A-R", "A-C", "B-C", "B-E", "A-E", "B-N" };
  int ncmp = G_N_ELEMENTS (cmps);
  int failures = 0, compared[7] = { 0 };
  Stats worst[7];
  int bar_idx = 0;
  for (int c = 0; bar_cmp_s && c < 5; c++)
    if (g_strcmp0 (bar_cmp_s, cmp_names[c]) == 0)
      bar_idx = c;
  memset (worst, 0, sizeof (worst));

  const char *default_inputs[] = { "cube", NULL };
  const char *const *ins = inputs ? (const char *const *) inputs : default_inputs;
  for (const char *const *ispec = ins; *ispec; ispec++) {
    Image im;
    if (!parse_input (*ispec, &im)) {
      g_printerr ("bad input %s\n", *ispec);
      return 2;
    }
    Path path[NPATHS];
    memset (path, 0, sizeof (path));
    GstElement *any = NULL;
    for (int k = 0; k < NPATHS; k++) {
      if (!chains[k])
        continue;
      if (!path_open (&path[k], labels[k], chains[k], &im))
        return 2;
      if (auto_cs && path[k].effect && g_object_class_find_property
          (G_OBJECT_GET_CLASS (path[k].effect), "source-colorimetry")) {
        GstVideoInfo vi;
        gchar *cs = NULL;
        if (gst_video_info_from_caps (&vi, im.caps))
          cs = GST_VIDEO_INFO_IS_RGB (&vi) ? g_strdup ("rgb") :
              gst_video_colorimetry_to_string (&vi.colorimetry);
        g_printerr ("path %s: source-colorimetry=%s\n", labels[k], cs);
        if (cs)
          g_object_set (path[k].effect, "source-colorimetry", cs, NULL);
        g_free (cs);
      }
      if (kf && path[k].effect && !attach_kf (path[k].effect, kf)) {
        g_printerr ("cannot attach keyframes %s to path %s\n", kf, labels[k]);
        return 2;
      }
      if (!any && path[k].effect)
        any = path[k].effect;
    }
    for (guint i = 0; i < pts->len; i++) {
      const char *point = g_ptr_array_index (pts, i);
      for (int k = 0; k < NPATHS; k++)
        if (chains[k] && path[k].effect && !apply_point (path[k].effect, point))
          return 2;
      gboolean neutral = !kf && is_neutral (any, point);
      for (guint t_i = 0; t_i < times->len; t_i++) {
        double t = g_array_index (times, double, t_i);
        GstClockTime ts = (GstClockTime) llround (t * GST_SECOND);
        GstSample *out[NPATHS] = { NULL };
        for (int k = 0; k < NPATHS; k++)
          if (chains[k] && !(out[k] = path_run (&path[k], &im, ts)))
            return 2;
        if (g_getenv ("GCS_EQUIV_DUMP")) {      /* debugging: raw RGBA of every path */
          for (int k = 0; k < NPATHS; k++) {
            if (!out[k])
              continue;
            GstMapInfo mi;
            gchar *fn = g_strdup_printf ("%s/%s_%u.rgba", g_getenv ("GCS_EQUIV_DUMP"),
                labels[k], i);
            if (gst_buffer_map (gst_sample_get_buffer (out[k]), &mi, GST_MAP_READ)) {
              g_file_set_contents (fn, (const gchar *) mi.data, mi.size, NULL);
              gst_buffer_unmap (gst_sample_get_buffer (out[k]), &mi);
            }
            g_free (fn);
          }
        }
        for (int c = 0; c < ncmp; c++) {
          int a = cmps[c][0], b = cmps[c][1];
          if (!out[a] || !out[b])
            continue;
          Stats st;
          if (!compare (out[a], out[b], &im, &st))
            return 2;
          Bar cbar = c == bar_idx ? bar : BAR_NONE;
          gboolean ok;
          if (c == 6 && !neutral)       /* B-N only means something at neutral */
            continue;
          if (c == 6) {         /* B-N: identical at a neutral point */
            cbar = bar;
            ok = !neutral || bar == BAR_NONE || (st.max[0] == 0 &&
                st.max[1] == 0 && st.max[2] == 0 && st.max[3] == 0);
            if (!neutral)
              cbar = BAR_NONE;
          } else {
            /* Only A-B (both sides GL/RGBA) promises a byte-identical neutral
             * point; B-N checks the GPU effect's own neutrality. B-C and the
             * others cross glcolorconvert vs videoconvert, which differ at
             * neutral already. */
            ok = passes (&st, cbar, neutral && c == 0);
          }
          print_line (cmp_names[c], &im, point, t, &st, ok, cbar);
          compared[c]++;
          if (!ok)
            failures++;
          for (int ch = 0; ch < 4; ch++) {
            if (st.max[ch] > worst[c].max[ch])
              worst[c].max[ch] = st.max[ch];
            if (st.mean[ch] > worst[c].mean[ch])
              worst[c].mean[ch] = st.mean[ch];
          }
        }
        for (int k = 0; k < NPATHS; k++)
          if (out[k])
            gst_sample_unref (out[k]);
      }
    }
    for (int k = 0; k < NPATHS; k++)
      path_close (&path[k]);
    g_free (im.rgba);
    gst_buffer_unref (im.buf);
    gst_caps_unref (im.caps);
  }
  for (int c = 0; c < ncmp; c++) {
    if (!compared[c])
      continue;
    printf ("SUMMARY %s: %d comparisons%s; worst max R/G/B/A %d/%d/%d/%d, "
        "worst mean %.3f/%.3f/%.3f/%.3f\n", cmp_names[c], compared[c],
        (c == bar_idx || c == 6) && bar != BAR_NONE ? "" : " (no bar)", worst[c].max[0],
        worst[c].max[1], worst[c].max[2], worst[c].max[3], worst[c].mean[0],
        worst[c].mean[1], worst[c].mean[2], worst[c].mean[3]);
  }
  if (bar != BAR_NONE && compared[bar_idx])
    printf ("BAR %s (+B-N at neutral points): %d over the bar of %d\n",
        cmp_names[bar_idx], failures, compared[bar_idx]);
  /* No exit handlers: NVIDIA's EGL one frees state that a GL streaming thread
   * still ending needs (SIGSEGV in its thread-exit hook, 2026-12-24). */
  fflush (NULL);
  _exit (failures ? 1 : 0);
}
