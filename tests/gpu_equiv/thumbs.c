/*
 * Node thumbnails of gccgradegraph / gcsgradegraph ("node-thumbs").
 * Build: tests/gpu_equiv/build.sh (-> build-equiv/thumbs); run through
 * tests/gpu_equiv/run.sh's environment, e.g.
 *   GCS_EQUIV_BIN=thumbs tests/gpu_equiv/run.sh gpu
 *
 * For both elements, on a 1920x1080 moving test pattern:
 *   1. thumbs on: every frame of a seek-like sequence (PTS jumps) posts one
 *      "gcs-node-thumbs" message with src + every node on the path (a
 *      dangling node has none), cells of the right size, non-empty pictures,
 *      and the cell of a desaturating node is grey while src is not.
 *   2. playback-like sequence (PTS +40 ms, frames pushed as fast as possible
 *      but paced to real time): at most 4 messages per second.
 *   3. thumbs on vs off: every output frame byte-identical.
 *   4. a graph change (node param) gives a new message right away whose
 *      cell changed.
 *   5. thumbs off: no message at all.
 *   6. small frame (320x180, narrower than the atlas): every cell has its
 *      picture, GL and CPU cells agree.
 *   7. cost: mean wall time per frame with thumbs off vs thumbs on with a
 *      thumbnail on EVERY frame (worst case; the real rate is <= 4/s).
 * Exit 0 = all checks passed.
 */
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gstglgradegraph.h"
#include "gstcsgradegraph.h"

#define W 1920
#define H 1080

static int fails;

static void
check (const char *what, gboolean ok, const char *detail)
{
  printf ("%s %s%s%s\n", ok ? "PASS" : "FAIL", what, detail ? " - " : "",
      detail ? detail : "");
  fflush (stdout);
  if (!ok)
    fails++;
}

static const char *GRAPH =
    "{\"nodes\":[{\"id\":\"n1\",\"type\":\"corrector\",\"params\":{\"gain-r\":1.3}},"
    "{\"id\":\"n2\",\"type\":\"corrector\",\"params\":{\"saturation\":0.0}},"
    "{\"id\":\"n3\",\"type\":\"corrector\",\"params\":{\"lift-master\":0.2}},"
    "{\"id\":\"m1\",\"type\":\"parallel\",\"params\":{}},"
    "{\"id\":\"d1\",\"type\":\"corrector\",\"params\":{\"gain-g\":2}}],"
    "\"links\":[{\"from\":\"src\",\"to\":\"n1\"},{\"from\":\"n1\",\"to\":\"n2\"},"
    "{\"from\":\"src\",\"to\":\"n3\"},{\"from\":\"n2\",\"to\":\"m1\",\"port\":0},"
    "{\"from\":\"n3\",\"to\":\"m1\",\"port\":1},{\"from\":\"m1\",\"to\":\"out\"},"
    "{\"from\":\"n1\",\"to\":\"d1\"}]}";

static int fw = W, fh = H;       /* frame size of the pipelines opened next */

typedef struct
{
  GstElement *pipe, *src, *sink, *fx;
  GstBus *bus;
} P;

static gboolean
p_open (P * p, gboolean gl)
{
  gchar *desc = g_strdup_printf ("appsrc name=src format=time "
      "caps=video/x-raw,format=RGBA,width=%d,height=%d,framerate=25/1 ! %s ! "
      "appsink name=sink sync=false", fw, fh, gl ?
      "glupload ! glcolorconvert ! gccgradegraph name=fx ! glcolorconvert ! "
      "gldownload ! video/x-raw,format=RGBA" :
      "gcsgradegraph name=fx");
  GError *err = NULL;
  p->pipe = gst_parse_launch (desc, &err);
  g_free (desc);
  if (!p->pipe) {
    printf ("pipeline: %s\n", err->message);
    return FALSE;
  }
  p->src = gst_bin_get_by_name (GST_BIN (p->pipe), "src");
  p->sink = gst_bin_get_by_name (GST_BIN (p->pipe), "sink");
  p->fx = gst_bin_get_by_name (GST_BIN (p->pipe), "fx");
  p->bus = gst_element_get_bus (p->pipe);
  g_object_set (p->fx, "graph", GRAPH, NULL);
  gst_element_set_state (p->pipe, GST_STATE_PLAYING);
  return TRUE;
}

static void
p_close (P * p)
{
  gst_element_set_state (p->pipe, GST_STATE_NULL);
  gst_object_unref (p->bus);
  gst_object_unref (p->src);
  gst_object_unref (p->sink);
  gst_object_unref (p->fx);
  gst_object_unref (p->pipe);
}

static guint8 *frame_data;

static GstBuffer *
make_frame (int k)
{
  if (!frame_data)
    frame_data = g_malloc ((gsize) W * H * 4);
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      guint8 *q = frame_data + ((gsize) y * W + x) * 4;
      q[0] = (x + 3 * k) & 255;
      q[1] = (y * 255) / H;
      q[2] = ((x ^ y) + k) & 255;
      q[3] = 255;
    }
  return gst_buffer_new_memdup (frame_data, (gsize) W * H * 4);
}

/* Pushes one frame, returns the output (caller unrefs). */
static GstSample *
p_run (P * p, GstBuffer * frame, GstClockTime pts)
{
  GstBuffer *b = gst_buffer_copy (frame);
  GST_BUFFER_PTS (b) = pts;
  GST_BUFFER_DURATION (b) = GST_SECOND / 25;
  gst_app_src_push_buffer (GST_APP_SRC (p->src), b);
  return gst_app_sink_try_pull_sample (GST_APP_SINK (p->sink), 30 * GST_SECOND);
}

typedef struct
{
  gchar *ids;
  gint count, cols, cw, ch;
  GBytes *data;
} Msg;

/* Collects queued thumbnail messages; returns how many, keeps the last. */
static int
drain (P * p, Msg * last)
{
  int n = 0;
  GstMessage *m;
  while ((m = gst_bus_pop_filtered (p->bus, GST_MESSAGE_ELEMENT))) {
    const GstStructure *s = gst_message_get_structure (m);
    if (gst_structure_has_name (s, "gcs-node-thumbs")) {
      n++;
      if (last) {
        GstBuffer *buf = NULL;
        g_free (last->ids);
        if (last->data)
          g_bytes_unref (last->data);
        last->ids = g_strdup (gst_structure_get_string (s, "ids"));
        gst_structure_get (s, "count", G_TYPE_INT, &last->count, "columns",
            G_TYPE_INT, &last->cols, "cell-width", G_TYPE_INT, &last->cw,
            "cell-height", G_TYPE_INT, &last->ch, "data", GST_TYPE_BUFFER, &buf,
            NULL);
        GstMapInfo mi;
        gst_buffer_map (buf, &mi, GST_MAP_READ);
        last->data = g_bytes_new (mi.data, mi.size);
        gst_buffer_unmap (buf, &mi);
        gst_buffer_unref (buf);
      }
    }
    gst_message_unref (m);
  }
  return n;
}

/* mean |r-g| + |g-b| and mean value of cell i */
static void
cell_stats (const Msg * m, int i, double *chroma, double *mean)
{
  gsize sz;
  const guint8 *d = g_bytes_get_data (m->data, &sz);
  int aw = m->cw * m->cols, x0 = (i % m->cols) * m->cw, y0 = (i / m->cols) * m->ch;
  double c = 0, v = 0;
  for (int y = 0; y < m->ch; y++)
    for (int x = 0; x < m->cw; x++) {
      const guint8 *q = d + ((gsize) (y0 + y) * aw + x0 + x) * 4;
      c += abs (q[0] - q[1]) + abs (q[1] - q[2]);
      v += q[0] + q[1] + q[2];
    }
  *chroma = c / (m->cw * m->ch);
  *mean = v / (3.0 * m->cw * m->ch);
}

static gboolean
same_sample (GstSample * a, GstSample * b)
{
  GstMapInfo ma, mb;
  gboolean same;
  gst_buffer_map (gst_sample_get_buffer (a), &ma, GST_MAP_READ);
  gst_buffer_map (gst_sample_get_buffer (b), &mb, GST_MAP_READ);
  same = ma.size == mb.size && memcmp (ma.data, mb.data, ma.size) == 0;
  gst_buffer_unmap (gst_sample_get_buffer (a), &ma);
  gst_buffer_unmap (gst_sample_get_buffer (b), &mb);
  return same;
}

static void
run (gboolean gl)
{
  const char *tag = gl ? "GL" : "CPU";
  char what[256], det[512];
  P on, off;
  Msg m = { 0 };
  GstBuffer *frames[4];

  for (int k = 0; k < 4; k++)
    frames[k] = make_frame (k);
  if (!p_open (&on, gl) || !p_open (&off, gl)) {
    fails++;
    return;
  }
  g_object_set (on.fx, "node-thumbs", TRUE, "node-thumb-width", 96, NULL);

  /* 1 + 3: seek-like frames */
  int msgs = 0;
  gboolean identical = TRUE;
  for (int i = 0; i < 8; i++) {
    GstClockTime pts = (GstClockTime) (i * 7 % 5) * GST_SECOND;
    GstSample *a = p_run (&on, frames[i % 4], pts);
    GstSample *b = p_run (&off, frames[i % 4], pts);
    if (!a || !b || !same_sample (a, b))
      identical = FALSE;
    if (a)
      gst_sample_unref (a);
    if (b)
      gst_sample_unref (b);
    msgs += drain (&on, &m);
  }
  g_snprintf (what, sizeof what, "%s: one message per seek-like frame", tag);
  g_snprintf (det, sizeof det, "%d messages for 8 frames (PTS 0,2,4,1,3,0,2,4: "
      "repeated PTS 0 after 4 s is a seek too)", msgs);
  check (what, msgs == 8, det);
  g_snprintf (what, sizeof what, "%s: output byte-identical with thumbs on", tag);
  check (what, identical, NULL);
  g_snprintf (what, sizeof what, "%s: layout src + nodes on the path", tag);
  g_snprintf (det, sizeof det, "ids=%s count=%d cell %dx%d cols %d",
      m.ids ? g_strescape (m.ids, NULL) : "-", m.count, m.cw, m.ch, m.cols);
  check (what, m.ids && strcmp (m.ids, "src\nn1\nn2\nn3\nm1") == 0
      && m.count == 5 && m.cw == 96 && m.ch == 54 && m.cols == 5, det);
  if (m.data) {
    double cs, vs, c1, v1, c2, v2;
    cell_stats (&m, 0, &cs, &vs);
    cell_stats (&m, 1, &c1, &v1);
    cell_stats (&m, 2, &c2, &v2);
    g_snprintf (what, sizeof what, "%s: cells show the node outputs", tag);
    g_snprintf (det, sizeof det, "src chroma %.1f mean %.1f, n1 chroma %.1f, "
        "n2 (saturation 0) chroma %.2f", cs, vs, c1, c2);
    check (what, cs > 20 && vs > 20 && c1 > 20 && c2 < 1.0, det);
  }

  /* 4: a graph change -> a new message right away, n1's cell changes */
  {
    double c_before, v_before, c_after, v_after;
    cell_stats (&m, 1, &c_before, &v_before);
    gchar *g2 = g_strdup (GRAPH);
    gchar *p = strstr (g2, "\"gain-r\":1.3");
    memcpy (p, "\"gain-r\":0.2", 12);
    g_object_set (on.fx, "graph", g2, NULL);
    g_free (g2);
    GstSample *a = p_run (&on, frames[(8 - 1) % 4], 4 * GST_SECOND);
    if (a)
      gst_sample_unref (a);
    int n = drain (&on, &m);
    cell_stats (&m, 1, &c_after, &v_after);
    g_snprintf (what, sizeof what, "%s: node param change -> new thumbs", tag);
    g_snprintf (det, sizeof det, "%d message(s) for the same PTS, n1 mean "
        "%.1f -> %.1f", n, v_before, v_after);
    check (what, n == 1 && fabs (v_before - v_after) > 5, det);
  }

  /* 2: playback pace: 2 s of frames at 25 fps in real time */
  {
    gint64 t0 = g_get_monotonic_time ();
    int n = 0;
    for (int i = 0; i < 50; i++) {
      GstSample *a = p_run (&on, frames[i % 4], 10 * GST_SECOND +
          (GstClockTime) i * GST_SECOND / 25);
      if (a)
        gst_sample_unref (a);
      n += drain (&on, NULL);
      gint64 due = t0 + (gint64) (i + 1) * 40000;
      gint64 now = g_get_monotonic_time ();
      if (due > now)
        g_usleep (due - now);
    }
    double secs = (g_get_monotonic_time () - t0) / 1e6;
    g_snprintf (what, sizeof what, "%s: playback rate limit (<= 4/s)", tag);
    g_snprintf (det, sizeof det, "%d messages in %.2f s of playback", n, secs);
    check (what, n >= 4 && n <= (int) (4 * secs) + 2, det);
  }

  /* 5: off -> nothing */
  {
    g_object_set (on.fx, "node-thumbs", FALSE, NULL);
    int n = 0;
    for (int i = 0; i < 5; i++) {
      GstSample *a = p_run (&on, frames[i % 4], (GstClockTime) (20 + 3 * i) *
          GST_SECOND);
      if (a)
        gst_sample_unref (a);
      n += drain (&on, NULL);
    }
    g_snprintf (what, sizeof what, "%s: no messages with node-thumbs off", tag);
    g_snprintf (det, sizeof det, "%d", n);
    check (what, n == 0, det);
  }

  /* 7: cost per frame, thumbs on EVERY frame (seek-like PTS) vs off */
  {
    double t[2];
    for (int mode = 0; mode < 2; mode++) {
      P *p = mode ? &on : &off;
      g_object_set (on.fx, "node-thumbs", mode == 1, NULL);
      for (int i = 0; i < 5; i++) {     /* warm up */
        GstSample *a = p_run (p, frames[i % 4], (GstClockTime) (100 + i * 3) *
            GST_SECOND);
        if (a)
          gst_sample_unref (a);
        drain (p, NULL);
      }
      gint64 t0 = g_get_monotonic_time ();
      const int N = 40;
      for (int i = 0; i < N; i++) {
        GstSample *a = p_run (p, frames[i % 4], (GstClockTime) (200 + i * 3) *
            GST_SECOND);
        if (a)
          gst_sample_unref (a);
        drain (p, NULL);
      }
      t[mode] = (g_get_monotonic_time () - t0) / 1000.0 / N;
    }
    printf ("COST %s: %.2f ms/frame thumbs off, %.2f ms/frame with a thumbnail "
        "atlas on every frame (+%.2f ms; at <= 4/s during playback that is "
        "<= %.2f ms per second)\n", tag, t[0], t[1], t[1] - t[0],
        4 * (t[1] - t[0]));
    fflush (stdout);
  }

  p_close (&on);
  p_close (&off);
  for (int k = 0; k < 4; k++)
    gst_buffer_unref (frames[k]);
  g_free (m.ids);
  if (m.data)
    g_bytes_unref (m.data);
}

/* 6: the atlas (5 cells of 96) is wider than the frame */
static void
run_small (void)
{
  double mean[2][5] = { {0} };
  char det[512] = "";
  gboolean ok = TRUE;
  fw = 320;
  fh = 180;
  GstBuffer *f = gst_buffer_new_allocate (NULL, fw * fh * 4, NULL);
  GstMapInfo mi;
  gst_buffer_map (f, &mi, GST_MAP_WRITE);
  for (int i = 0; i < fw * fh; i++) {
    mi.data[i * 4] = 60 + (i % fw) / 4;
    mi.data[i * 4 + 1] = 60 + (i / fw) / 2;
    mi.data[i * 4 + 2] = 90;
    mi.data[i * 4 + 3] = 255;
  }
  gst_buffer_unmap (f, &mi);
  for (int gl = 0; gl < 2; gl++) {
    P p;
    Msg m = { 0 };
    if (!p_open (&p, gl)) {
      fails++;
      return;
    }
    g_object_set (p.fx, "node-thumbs", TRUE, "node-thumb-width", 96, NULL);
    GstSample *a = p_run (&p, f, 0);
    if (a)
      gst_sample_unref (a);
    if (drain (&p, &m) == 1 && m.count == 5)
      for (int i = 0; i < 5; i++) {
        double c;
        cell_stats (&m, i, &c, &mean[gl][i]);
      }
    p_close (&p);
    g_free (m.ids);
    if (m.data)
      g_bytes_unref (m.data);
  }
  gst_buffer_unref (f);
  for (int i = 0; i < 5; i++) {
    ok = ok && mean[0][i] > 20 && fabs (mean[0][i] - mean[1][i]) < 3;
    g_snprintf (det + strlen (det), sizeof det - strlen (det), "%.1f/%.1f ",
        mean[0][i], mean[1][i]);
  }
  check ("frame smaller than the atlas: every cell has its picture (CPU/GL)",
      ok, det);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  gst_gl_grade_graph_register ();
  gst_cs_grade_graph_register ();
  run (TRUE);
  run (FALSE);
  run_small ();
  printf ("%s\n", fails ? "FAIL" : "PASS");
  return fails ? 1 : 0;
}
