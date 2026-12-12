/*
 * gccwipe vs smptealpha equivalence harness (tests/wipe_equiv/wipe_equiv.c).
 *
 * For every wipe type (all 64 of smptealpha, or a list), both invert
 * settings and a list of positions, feeds the same RGBA frame through
 *
 *   ref: appsrc ! smptealpha type=T invert=I border=B position=P ! appsink
 *   gpu: appsrc ! glupload ! gccwipe  type=T invert=I border=B position=P
 *          ! gldownload ! appsink
 *
 * and compares the RGBA outputs per channel. Both pipelines are persistent:
 * type / invert / position are changed between buffers, so the in-place
 * change path of gccwipe (dirty mask, re-upload) is covered too. Each
 * buffer is pushed and pulled before the next property change, so the
 * outcome is deterministic.
 *
 *   wipe_equiv [--size WxH] [--types all|1,2,201] [--invert 0|1|both]
 *              [--positions 0,0.25,...] [--border N] [--alpha]
 *              [--max-alpha N] [--max-rgb N] [--fresh] [--time]
 *
 *   --alpha    input alpha is a per-pixel pattern instead of 255 (checks the
 *              alpha scaling; the application only ever feeds 255)
 *   --fresh    a new pipeline pair per (type, invert) instead of one pair
 *   --time     print the mask generation time (clock types, this size) and
 *              exit
 *
 * Exit 0 = every point within --max-alpha/--max-rgb (default 0/0), 1 =
 * mismatch, 2 = harness error. Build/run only through build.sh / run.sh.
 */
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gstglwipe.h"
#include "wipemask/gstmask.h"

typedef struct
{
  GstElement *pipe, *src, *sink, *wipe;
} Pipe;

static gint W = 640, H = 360;
static gint fps = 25;
static guint64 frame_no = 0;

static Pipe *
make_pipe (gboolean gpu, gint border)
{
  Pipe *p = g_new0 (Pipe, 1);
  gchar *desc;
  GError *err = NULL;
  GstCaps *caps;

  if (gpu)
    desc = g_strdup_printf ("appsrc name=src format=time ! glupload ! "
        "gccwipe name=wipe border=%d ! gldownload ! "
        "video/x-raw,format=RGBA ! appsink name=sink sync=false", border);
  else
    desc = g_strdup_printf ("appsrc name=src format=time ! "
        "smptealpha name=wipe border=%d ! "
        "video/x-raw,format=RGBA ! appsink name=sink sync=false", border);
  p->pipe = gst_parse_launch (desc, &err);
  g_free (desc);
  if (!p->pipe) {
    g_printerr ("parse: %s\n", err ? err->message : "?");
    exit (2);
  }
  p->src = gst_bin_get_by_name (GST_BIN (p->pipe), "src");
  p->sink = gst_bin_get_by_name (GST_BIN (p->pipe), "sink");
  p->wipe = gst_bin_get_by_name (GST_BIN (p->pipe), "wipe");
  caps = gst_caps_new_simple ("video/x-raw", "format", G_TYPE_STRING, "RGBA",
      "width", G_TYPE_INT, W, "height", G_TYPE_INT, H, "framerate",
      GST_TYPE_FRACTION, fps, 1, NULL);
  g_object_set (p->src, "caps", caps, NULL);
  gst_caps_unref (caps);
  if (gst_element_set_state (p->pipe, GST_STATE_PLAYING) ==
      GST_STATE_CHANGE_FAILURE) {
    g_printerr ("cannot start pipeline\n");
    exit (2);
  }
  return p;
}

static void
free_pipe (Pipe * p)
{
  gst_element_set_state (p->pipe, GST_STATE_NULL);
  gst_object_unref (p->src);
  gst_object_unref (p->sink);
  gst_object_unref (p->wipe);
  gst_object_unref (p->pipe);
  g_free (p);
}

/* pushes the frame, returns the pulled RGBA bytes (W*H*4, tightly packed) */
static guint8 *
run_frame (Pipe * p, const guint8 * in)
{
  GstBuffer *buf = gst_buffer_new_allocate (NULL, (gsize) W * H * 4, NULL);
  GstSample *s;
  GstVideoInfo vi;
  GstVideoFrame f;
  guint8 *out;
  gint y;

  gst_buffer_fill (buf, 0, in, (gsize) W * H * 4);
  GST_BUFFER_PTS (buf) = gst_util_uint64_scale (frame_no, GST_SECOND, fps);
  GST_BUFFER_DURATION (buf) = GST_SECOND / fps;
  if (gst_app_src_push_buffer (GST_APP_SRC (p->src), buf) != GST_FLOW_OK) {
    g_printerr ("push failed\n");
    exit (2);
  }
  s = gst_app_sink_try_pull_sample (GST_APP_SINK (p->sink), 20 * GST_SECOND);
  if (!s) {
    g_printerr ("no sample (timeout / error)\n");
    exit (2);
  }
  gst_video_info_from_caps (&vi, gst_sample_get_caps (s));
  if (!gst_video_frame_map (&f, &vi, gst_sample_get_buffer (s), GST_MAP_READ)) {
    g_printerr ("map failed\n");
    exit (2);
  }
  if (GST_VIDEO_FRAME_WIDTH (&f) != W || GST_VIDEO_FRAME_HEIGHT (&f) != H) {
    g_printerr ("output size %dx%d != %dx%d\n", GST_VIDEO_FRAME_WIDTH (&f),
        GST_VIDEO_FRAME_HEIGHT (&f), W, H);
    exit (2);
  }
  out = g_malloc ((gsize) W * H * 4);
  for (y = 0; y < H; y++)
    memcpy (out + (gsize) y * W * 4, (guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&f,
            0) + (gsize) y * GST_VIDEO_FRAME_PLANE_STRIDE (&f, 0), (gsize) W * 4);
  gst_video_frame_unmap (&f);
  gst_sample_unref (s);
  return out;
}

static guint8 *
make_input (gboolean alpha_pattern)
{
  guint8 *d = g_malloc ((gsize) W * H * 4);
  gint x, y;

  for (y = 0; y < H; y++)
    for (x = 0; x < W; x++) {
      guint8 *p = d + ((gsize) y * W + x) * 4;
      guint32 h = (guint32) x * 2654435761u ^ (guint32) y * 40503u;

      h ^= h >> 13;
      h *= 0x5bd1e995u;
      h ^= h >> 15;
      p[0] = (x * 255 / (W > 1 ? W - 1 : 1)) ^ (h & 0x1f);
      p[1] = (y * 255 / (H > 1 ? H - 1 : 1)) ^ ((h >> 5) & 0x1f);
      p[2] = (h >> 10) & 0xff;
      p[3] = alpha_pattern ? 1 + ((h >> 18) % 255) : 255;
    }
  return d;
}

static void
set_type_ref (Pipe * p, gint type)
{
  /* smptealpha's "type" is an enum; the int value goes through GValue */
  GParamSpec *ps = g_object_class_find_property (G_OBJECT_GET_CLASS (p->wipe),
      "type");
  GValue v = G_VALUE_INIT;

  g_value_init (&v, ps->value_type);
  g_value_set_enum (&v, type);
  g_object_set_property (G_OBJECT (p->wipe), "type", &v);
  g_value_unset (&v);
}

static gint *
parse_list_i (const gchar * s, gint * n)
{
  gchar **t = g_strsplit (s, ",", -1);
  gint i, c = g_strv_length (t);
  gint *r = g_new (gint, c);

  for (i = 0; i < c; i++)
    r[i] = atoi (t[i]);
  g_strfreev (t);
  *n = c;
  return r;
}

static gdouble *
parse_list_d (const gchar * s, gint * n)
{
  gchar **t = g_strsplit (s, ",", -1);
  gint i, c = g_strv_length (t);
  gdouble *r = g_new (gdouble, c);

  for (i = 0; i < c; i++)
    r[i] = g_ascii_strtod (t[i], NULL);
  g_strfreev (t);
  *n = c;
  return r;
}

/* Pixels the upstream drawing code leaves undrawn for this (type, size):
 * detected by pre-filling the mask with a sentinel. smptealpha shows heap
 * garbage there; gccwipe gives them the left neighbour's value if that was
 * drawn, else the pixel above's (see gstglwipe.c). Returns W*H flags, and
 * *src = index of the pixel each takes its value from. */
static guint8 *
undrawn_pixels (gint type, gint **src)
{
  const GList *l;
  const GstMaskDefinition *def = NULL;
  GstMask m = { 0 };
  gsize i, n = (gsize) W * H;
  guint8 *u = g_malloc0 (n);
  gint x, y;

  gcc_wipemask_init ();
  for (l = gcc_wipemask_get_definitions (); l; l = l->next)
    if (((GstMaskDefinition *) l->data)->type == type)
      def = l->data;
  *src = g_new0 (gint, n);
  if (!def || W < 2 || H < 2)
    return u;
  m.type = type;
  m.bpp = 16;
  m.width = W;
  m.height = H;
  m.user_data = def->user_data;
  m.data = g_malloc (n * 4);
  for (i = 0; i < n; i++)
    m.data[i] = 0xffffffffu;
  def->draw_func (&m);
  for (i = 0; i < n; i++)
    u[i] = m.data[i] == 0xffffffffu;
  g_free (m.data);
  for (y = 0; y < H; y++)
    for (x = 0; x < W; x++) {
      gsize p = (gsize) y * W + x;

      if (!u[p])
        continue;
      if (x > 0 && !u[p - 1])
        (*src)[p] = p - 1;
      else if (y > 0)
        (*src)[p] = (gint) (p - W);
      else
        (*src)[p] = x > 0 ? (gint) (p - 1) : -1;
    }
  return u;
}

static void
time_masks (void)
{
  const gint types[] = { 1, 7, 24, 41, 67, 101, 201, 202, 205, 211, 221, 231, 241, 261, 264 };
  guint i;

  gcc_wipemask_init ();
  for (i = 0; i < G_N_ELEMENTS (types); i++) {
    gint64 t0 = g_get_monotonic_time ();
    GstMask *m = gcc_wipemask_factory_new (types[i], TRUE, 16, W, H);
    gint64 t1 = g_get_monotonic_time ();

    if (m) {
      printf ("MASKTIME type %d %dx%d %.1f ms\n", types[i], W, H,
          (t1 - t0) / 1000.0);
      gcc_wipemask_destroy (m);
    }
  }
}

int
main (int argc, char **argv)
{
  const gchar *types_s = "all", *inv_s = "both";
  const gchar *pos_s = "0,0.025,0.25,0.5,0.75,0.975,1";
  gboolean alpha = FALSE, fresh = FALSE, timeonly = FALSE;
  gint border = 0, max_alpha = 0, max_rgb = 0;
  gint *types, ntypes, npos, i, j, k, t, inv, ninv;
  gdouble *pos;
  guint8 *in;
  Pipe *ref = NULL, *gpu = NULL;
  gint64 points = 0, bad = 0;
  gint worst_a = 0, worst_rgb = 0;
  guint8 *undrawn_cache = NULL;
  gint *usrc_cache = NULL, cache_type = -1;
  gint64 undrawn_total = 0;

  gst_init (&argc, &argv);
  for (i = 1; i < argc; i++) {
    const gchar *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
#define ARG(n) (!strcmp (a, n) && v && ++i)
    if (ARG ("--size"))
      sscanf (v, "%dx%d", &W, &H);
    else if (ARG ("--types"))
      types_s = v;
    else if (ARG ("--invert"))
      inv_s = v;
    else if (ARG ("--positions"))
      pos_s = v;
    else if (ARG ("--border"))
      border = atoi (v);
    else if (ARG ("--max-alpha"))
      max_alpha = atoi (v);
    else if (ARG ("--max-rgb"))
      max_rgb = atoi (v);
    else if (!strcmp (a, "--alpha"))
      alpha = TRUE;
    else if (!strcmp (a, "--fresh"))
      fresh = TRUE;
    else if (!strcmp (a, "--time"))
      timeonly = TRUE;
    else {
      g_printerr ("bad argument %s\n", a);
      return 2;
    }
  }
  if (timeonly) {
    time_masks ();
    return 0;
  }
  if (!gst_gl_wipe_register ()) {
    g_printerr ("cannot register gccwipe\n");
    return 2;
  }
  if (!strcmp (types_s, "all")) {
    const GList *l;

    gcc_wipemask_init ();
    types = g_new (gint, 128);
    ntypes = 0;
    for (l = gcc_wipemask_get_definitions (); l && ntypes < 128; l = l->next)
      types[ntypes++] = ((GstMaskDefinition *) l->data)->type;
  } else
    types = parse_list_i (types_s, &ntypes);
  pos = parse_list_d (pos_s, &npos);
  ninv = !strcmp (inv_s, "both") ? 2 : 1;
  in = make_input (alpha);

  for (i = 0; i < ntypes; i++) {
    t = types[i];
    for (k = 0; k < ninv; k++) {
      inv = ninv == 2 ? k : atoi (inv_s);
      if (fresh || !ref) {
        if (ref) {
          free_pipe (ref);
          free_pipe (gpu);
        }
        ref = make_pipe (FALSE, border);
        gpu = make_pipe (TRUE, border);
      }
      if (cache_type != t) {
        g_free (undrawn_cache);
        g_free (usrc_cache);
        undrawn_cache = undrawn_pixels (t, &usrc_cache);
        cache_type = t;
      }
      for (j = 0; j < npos; j++) {
        guint8 *a, *b;
        gsize n;
        gint ma = 0, mr = 0;
        gint64 diffpx = 0;
        gint64 undrawn_bad = 0, undrawn_n = 0;
        gint bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;

        guint8 *und = undrawn_cache;
        gint *usrc = usrc_cache;

        set_type_ref (ref, t);
        g_object_set (ref->wipe, "invert", inv, "position", pos[j], NULL);
        g_object_set (gpu->wipe, "type", t, "invert", inv, "position", pos[j],
            NULL);
        a = run_frame (ref, in);
        b = run_frame (gpu, in);
        frame_no++;
        for (n = 0; n < (gsize) W * H; n++) {
          gint c, d, rowdiff = 0;

          if (und[n]) {
            /* upstream garbage pixel: RGB must still match, alpha follows
             * the neighbour gccwipe's contract names (with a per-pixel input
             * alpha only: not above the input alpha) */
            gint s = usrc[n];
            gboolean ok = TRUE;

            undrawn_n++;
            for (c = 0; c < 3; c++)
              if (a[n * 4 + c] != b[n * 4 + c])
                ok = FALSE;
            if (alpha) {
              if (b[n * 4 + 3] > in[n * 4 + 3])
                ok = FALSE;
            } else if (s >= 0 ? b[n * 4 + 3] != b[(gsize) s * 4 + 3] : FALSE)
              ok = FALSE;
            if (!ok)
              undrawn_bad++;
            continue;
          }
          for (c = 0; c < 4; c++) {
            d = abs ((gint) a[n * 4 + c] - (gint) b[n * 4 + c]);
            if (c == 3) {
              if (d > ma)
                ma = d;
            } else if (d > mr)
              mr = d;
            if (d)
              rowdiff = 1;
          }
          if (rowdiff) {
            gint px = n % W, py = n / W;

            if (!diffpx) {
              bx0 = bx1 = px;
              by0 = by1 = py;
            }
            bx0 = MIN (bx0, px);
            bx1 = MAX (bx1, px);
            by0 = MIN (by0, py);
            by1 = MAX (by1, py);
          }
          diffpx += rowdiff;
        }
        points++;
        if (ma > worst_a)
          worst_a = ma;
        if (mr > worst_rgb)
          worst_rgb = mr;
        undrawn_total += undrawn_n;
        if (undrawn_bad) {
          bad++;
          printf ("MISMATCH type %d invert %d pos %g: %" G_GINT64_FORMAT
              " of %" G_GINT64_FORMAT " upstream-undrawn pixels wrong\n", t,
              inv, pos[j], undrawn_bad, undrawn_n);
        }
        if (ma > max_alpha || mr > max_rgb) {
          bad++;
          printf ("MISMATCH type %d invert %d pos %g: alpha max %d rgb max %d "
              "(%" G_GINT64_FORMAT " px differ, bbox x %d..%d y %d..%d)\n", t,
              inv, pos[j], ma, mr, diffpx, bx0, bx1, by0, by1);
        }
        g_free (a);
        g_free (b);
      }
    }
  }
  printf ("RESULT %dx%d border %d%s: %" G_GINT64_FORMAT " points, %"
      G_GINT64_FORMAT " bad, worst alpha %d, worst rgb %d -> %s\n", W, H,
      border, alpha ? " alpha-pattern" : "", points, bad, worst_a, worst_rgb,
      bad ? "FAIL" : "PASS");
  printf ("(%" G_GINT64_FORMAT " upstream-undrawn pixel comparisons excluded "
      "from alpha max, checked against the fill rule)\n", undrawn_total);
  return bad ? 1 : 0;
}
