/* GPU Cine Studio - "gcsgradegraph": a clip's whole colour grade (node
 * graph) on the CPU.
 *
 * The CPU twin of "gccgradegraph" (src/core/gl/gstglgradegraph.c): a
 * GstVideoFilter on RGBA frames with the same "graph" property. The graph is
 * parsed and planned by the very same code (src/core/gl/gstgradegraphcommon.h,
 * where the semantics and blend formulas are documented); this file runs the
 * plan's ops on 8-bit RGBA buffers, in the same float operations and order as
 * the GLSL, rounding every intermediate result to 8 bits exactly where the
 * GPU's RGBA8 textures do. Used by the "gradegraph" registry entry when the
 * timeline is not in GL mode (CPU mode, export without GL), so a CPU-mode
 * grade - LUT nodes included - never touches the GPU.
 */

#include "gstcsgradegraph.h"
#include "../gl/gstgradegraphcommon.h"

#include <gst/video/video.h>

GST_DEBUG_CATEGORY_STATIC (gst_cs_grade_graph_debug);
#define GST_CAT_DEFAULT gst_cs_grade_graph_debug

enum
{
  PROP_0,
  PROP_GRAPH,
  PROP_NODE_THUMBS,
  PROP_NODE_THUMB_WIDTH,
  PROP_PROBE_NODE,
  PROP_PROBE_WIDTH,
};

struct _GstCsGradeGraph
{
  GstVideoFilter parent;

  GMutex lock;
  gchar *graph_str;
  GgGraph *graph;
  gchar *last_warning;
  guint graph_gen;
  gboolean node_thumbs;
  gint node_thumb_width;
  gchar *probe_node;            /* "" = no probe (gstgradegraphcommon.h) */
  gint probe_width;
  guint probe_gen;
  GgThumbClock probe_clock;

  /* streaming thread only: reusable intermediate images */
  guint8 **slots;
  gint n_slot_bufs;
  gsize slot_size;
  GgThumbClock thumb_clock;
};

G_DEFINE_TYPE (GstCsGradeGraph, gst_cs_grade_graph, GST_TYPE_VIDEO_FILTER)

#define CAPS_STR GST_VIDEO_CAPS_MAKE ("RGBA")

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS (CAPS_STR));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS (CAPS_STR));

/* An image: the 8-bit input/output frame or a 16-bit intermediate. */
typedef struct
{
  guint8 *d8;
  guint16 *d16;
  gsize stride;                 /* bytes */
} Img;

/* unorm framebuffer writes: clamp, round to nearest */
static inline guint8
to_u8 (gfloat v)
{
  v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
  return (guint8) (v * 255.0f + 0.5f);
}

static inline guint16
to_u16 (gfloat v)
{
  v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
  return (guint16) (v * 65535.0f + 0.5f);
}

static void
load_row (Img im, gint y, gint w, gfloat * row)
{
  if (im.d8) {
    const guint8 *p = im.d8 + (gsize) y * im.stride;
    for (gint i = 0; i < w * 4; i++)
      row[i] = p[i] / 255.0f;
  } else {
    const guint16 *p = (const guint16 *) ((const guint8 *) im.d16 +
        (gsize) y * im.stride);
    for (gint i = 0; i < w * 4; i++)
      row[i] = p[i] / 65535.0f;
  }
}

static void
store_row (Img im, gint y, gint w, const gfloat * row)
{
  if (im.d8) {
    guint8 *p = im.d8 + (gsize) y * im.stride;
    for (gint i = 0; i < w * 4; i++)
      p[i] = to_u8 (row[i]);
  } else {
    guint16 *p = (guint16 *) ((guint8 *) im.d16 + (gsize) y * im.stride);
    for (gint i = 0; i < w * 4; i++)
      p[i] = to_u16 (row[i]);
  }
}

/* Steps 1-6 of the corrector for every possible 16-bit input value (an
 * 8-bit value i is the 16-bit value i * 257, exactly), computed once per
 * graph on the streaming thread (the graph belongs to this element). */
static const gfloat *
corrector_table (GgNode * n)
{
  if (!n->chan) {
    gfloat *t = g_new (gfloat, 3 * 65536);
    for (int c = 0; c < 3; c++)
      for (int i = 0; i < 65536; i++)
        t[c * 65536 + i] = gcc_grade_channel (&n->k, c, (gfloat) i / 65535.0f);
    n->chan = t;
  }
  return n->chan;
}

static const gfloat *
ref_table (GgNode * n)
{
  if (!n->ref) {
    gfloat *t = g_new (gfloat, 65536);
    for (int i = 0; i < 65536; i++)
      t[i] = gcc_grade_ref (&n->k, (gfloat) i / 65535.0f);
    n->ref = t;
  }
  return n->ref;
}

static inline gint
u16_index (gfloat v)
{
  return (gint) (v * 65535.0f + 0.5f);
}

/* ----------------------------------------------- Mid/Detail (the GPU's ops
 * MD_DOWN / MD_BLUR_H / MD_BLUR_V, same taps; one float per grid cell) */

/* GL_LINEAR + CLAMP_TO_EDGE along one axis of n texels at u in [0,1] */
static inline void
md_tap (gfloat u, gint n, gint * i0, gint * i1, gfloat * f)
{
  const gfloat p = u * (gfloat) n - 0.5f;
  const gfloat fl = floorf (p);
  *f = p - fl;
  *i0 = CLAMP ((gint) fl, 0, n - 1);
  *i1 = CLAMP ((gint) fl + 1, 0, n - 1);
}

/* Average of GG_MD_TAPS taps per cell in each direction. The taps form a
 * regular lattice, so the two directions are summed one after the other. */
static void
md_down (Img src, gint w, gint h, gfloat * grid, gint gw, gint gh,
    gfloat * row)
{
  const gint nx = gw * GG_MD_TAPS, ny = gh * GG_MD_TAPS;
  gint *x0 = g_new (gint, nx * 2), *x1 = x0 + nx;
  gfloat *fx = g_new (gfloat, nx);
  gfloat *lum = g_new (gfloat, w);
  gfloat *cols = g_new (gfloat, (gsize) gw * h);

  for (gint i = 0; i < nx; i++)
    md_tap (((gfloat) i + 0.5f) / (gfloat) nx, w, &x0[i], &x1[i], &fx[i]);
  for (gint y = 0; y < h; y++) {
    load_row (src, y, w, row);
    for (gint x = 0; x < w; x++)
      lum[x] = 0.2126f * row[x * 4] + 0.7152f * row[x * 4 + 1]
          + 0.0722f * row[x * 4 + 2];
    for (gint cx = 0; cx < gw; cx++) {
      gfloat s = 0.0f;
      for (gint i = cx * GG_MD_TAPS; i < (cx + 1) * GG_MD_TAPS; i++)
        s += lum[x0[i]] + (lum[x1[i]] - lum[x0[i]]) * fx[i];
      cols[(gsize) y * gw + cx] = s / (gfloat) GG_MD_TAPS;
    }
  }
  memset (grid, 0, sizeof (gfloat) * gw * gh);
  for (gint i = 0; i < ny; i++) {
    gint y0, y1;
    gfloat f, *g = grid + (gsize) (i / GG_MD_TAPS) * gw;
    md_tap (((gfloat) i + 0.5f) / (gfloat) ny, h, &y0, &y1, &f);
    const gfloat *a = cols + (gsize) y0 * gw, *b = cols + (gsize) y1 * gw;
    for (gint cx = 0; cx < gw; cx++)
      g[cx] += (a[cx] + (b[cx] - a[cx]) * f) / (gfloat) GG_MD_TAPS;
  }
  g_free (cols);
  g_free (lum);
  g_free (fx);
  g_free (x0);
}

static void
md_blur (const gfloat * in, gfloat * out, gint gw, gint gh, gboolean vert)
{
  gfloat w[GG_MD_RADIUS + 1];
  gg_md_weights (w);
  for (gint y = 0; y < gh; y++) {
    for (gint x = 0; x < gw; x++) {
      gfloat s = in[(gsize) y * gw + x] * w[0];
      for (gint i = 1; i <= GG_MD_RADIUS; i++) {
        const gfloat a = vert ? in[(gsize) MIN (y + i, gh - 1) * gw + x]
            : in[(gsize) y * gw + MIN (x + i, gw - 1)];
        const gfloat b = vert ? in[(gsize) MAX (y - i, 0) * gw + x]
            : in[(gsize) y * gw + MAX (x - i, 0)];
        s += (a + b) * w[i];
      }
      out[(gsize) y * gw + x] = s;
    }
  }
}

/* Step 0 for one row at v: in (untouched, for the matte) -> out */
static void
md_row (gfloat k, const gfloat * grid, gint gw, gint gh, gfloat v,
    const gfloat * in, gfloat * out, gint w)
{
  gint y0, y1;
  gfloat fy;
  md_tap (v, gh, &y0, &y1, &fy);
  const gfloat *a = grid + (gsize) y0 * gw, *b = grid + (gsize) y1 * gw;
  for (gint x = 0; x < w; x++, in += 4, out += 4) {
    gint x0, x1;
    gfloat fx;
    md_tap (((gfloat) x + 0.5f) / (gfloat) w, gw, &x0, &x1, &fx);
    const gfloat t = a[x0] + (a[x1] - a[x0]) * fx;
    const gfloat u = b[x0] + (b[x1] - b[x0]) * fx;
    gg_md_apply (k, t + (u - t) * fy, in, out);
    out[3] = in[3];
  }
}

/* src: the node's input, in: the same after Mid/Detail (== src without it);
 * v: the row's centre as a fraction of the height (0 = top), ar = W / H -
 * the matte's coordinates, as v_texcoord on the GPU */
static void
op_corrector (GgNode * n, const gfloat * src, const gfloat * in, gfloat * out,
    gint w, gfloat v, gfloat ar)
{
  const gboolean matte = gg_matte_active (&n->matte) && !n->deferred;
  const gboolean finish = matte || (n->mode != GG_BLEND_NORMAL && !n->deferred);
  const gfloat *t = corrector_table (n);
  const gfloat sat = n->k.saturation;
  const gboolean mid = n->k.use_lummix > 0.5f || n->k.use_tonal > 0.5f
      || n->k.use_hue > 0.5f;
  const gboolean boost = n->k.use_boost > 0.5f;
  const gboolean clip = n->k.use_clip > 0.5f;
  const gfloat *rt = n->k.use_lummix > 0.5f ? ref_table (n) : NULL;
  for (gint x = 0; x < w; x++, src += 4, in += 4, out += 4) {
    const gint i0 = u16_index (in[0]), i1 = u16_index (in[1]),
        i2 = u16_index (in[2]);
    gfloat r = t[i0];
    gfloat g = t[65536 + i1];
    gfloat b = t[2 * 65536 + i2];
    if (mid) {
      gfloat y[3] = { r, g, b };
      gfloat rf[3] = { 0.0f, 0.0f, 0.0f };
      if (rt) {
        rf[0] = rt[i0];
        rf[1] = rt[i1];
        rf[2] = rt[i2];
      }
      gcc_grade_mid (&n->k, y, rf);
      r = y[0];
      g = y[1];
      b = y[2];
    }
    gfloat l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    r = l + (r - l) * sat;
    g = l + (g - l) * sat;
    b = l + (b - l) * sat;
    if (boost) {
      gfloat y[3] = { r, g, b };
      gcc_grade_boost (&n->k, y);
      r = y[0];
      g = y[1];
      b = y[2];
    }
    const gfloat cr = r, cg = g, cb = b;        /* before the clamp */
    r = CLAMP (r, 0.0f, 1.0f);
    g = CLAMP (g, 0.0f, 1.0f);
    b = CLAMP (b, 0.0f, 1.0f);
    if (n->use_curves) {
      r = gcc_grade_curve_lookup (n->curve_table, 0, r);
      g = gcc_grade_curve_lookup (n->curve_table, 1, g);
      b = gcc_grade_curve_lookup (n->curve_table, 2, b);
      if (n->k.use_luma > 0.5f) {
        gfloat y[3] = { r, g, b };
        gcc_grade_luma_curve (n->curve_table, y);
        r = clip ? y[0] : CLAMP (y[0], 0.0f, 1.0f);
        g = clip ? y[1] : CLAMP (y[1], 0.0f, 1.0f);
        b = clip ? y[2] : CLAMP (y[2], 0.0f, 1.0f);
      }
    }
    if (clip) {
      r = gcc_grade_clip (&n->k, 0, r, cr);
      g = gcc_grade_clip (&n->k, 1, g, cg);
      b = gcc_grade_clip (&n->k, 2, b, cb);
    }
    if (finish) {
      gfloat y[3] = { r, g, b };
      gg_node_finish (n, matte, src, y, ((gfloat) x + 0.5f) / (gfloat) w, v,
          ar);
      r = y[0];
      g = y[1];
      b = y[2];
    }
    out[0] = r;
    out[1] = g;
    out[2] = b;
    out[3] = in[3];
  }
}

static void
op_lut (const GgNode * n, const gfloat * in, gfloat * out, gint w)
{
  const gfloat k = n->intensity;
  for (gint x = 0; x < w; x++, in += 4, out += 4) {
    gfloat o[3];
    gcc_lut3d_sample (n->lut, in, o);
    for (int c = 0; c < 3; c++)
      out[c] = in[c] + (o[c] - in[c]) * k;
    out[3] = in[3];
  }
}

/* A corrector's composite mode and matte after its LUT */
static void
op_composite (const GgNode * n, const gfloat * src, const gfloat * in,
    gfloat * out, gint w, gfloat v, gfloat ar)
{
  const gboolean matte = gg_matte_active (&n->matte);
  for (gint x = 0; x < w; x++, src += 4, in += 4, out += 4) {
    for (int c = 0; c < 3; c++)
      out[c] = in[c];
    out[3] = src[3];
    gg_node_finish (n, matte, src, out, ((gfloat) x + 0.5f) / (gfloat) w, v,
        ar);
  }
}

static void
op_mix (const GgOp * op, const GgNode * n, gfloat ** in, gfloat * out, gint w)
{
  for (gint x = 0; x < w; x++) {
    const gsize o = (gsize) x * 4;
    gfloat y[3];
    if (op->kind == GG_OP_SUM) {
      for (int c = 0; c < 3; c++)
        y[c] = in[0][o + c] * op->w[0];
      for (gint k = 1; k < op->n_in; k++)
        for (int c = 0; c < 3; c++)
          y[c] = y[c] + in[k][o + c] * op->w[k];
    } else {
      for (int c = 0; c < 3; c++)
        y[c] = in[0][o + c];
      for (gint k = 1; k < op->n_in; k++)
        gg_blend (n->mode, n->opacity, y, &in[k][o]);
    }
    out[o] = y[0];
    out[o + 1] = y[1];
    out[o + 2] = y[2];
    out[o + 3] = in[0][o + 3];
  }
}

static guint16 *
slot_buffer (GstCsGradeGraph * self, gint i, gsize size)
{
  if (size != self->slot_size) {
    for (gint k = 0; k < self->n_slot_bufs; k++)
      g_free (self->slots[k]);
    memset (self->slots, 0, sizeof (guint8 *) * self->n_slot_bufs);
    self->slot_size = size;
  }
  if (i >= self->n_slot_bufs) {
    self->slots = g_renew (guint8 *, self->slots, i + 1);
    for (gint k = self->n_slot_bufs; k <= i; k++)
      self->slots[k] = NULL;
    self->n_slot_bufs = i + 1;
  }
  if (!self->slots[i])
    self->slots[i] = g_malloc (size);
  return (guint16 *) self->slots[i];
}

/* ------------------------------------------------------- node thumbnails */

typedef struct
{
  gboolean on;
  gboolean probe;
  gint n, cols, cw, ch, aw, ah;
  gint *slots;
  gchar *ids;
  guint8 *atlas;
} Thumbs;

/* Box-filters image `im` (w x h) into atlas cell i (sparse box: up to 4x4
 * samples per thumbnail pixel). */
static void
thumb_cell (Thumbs * t, gint i, Img im, gint w, gint h)
{
  const gint x0 = (i % t->cols) * t->cw, y0 = (i / t->cols) * t->ch;
  for (gint ty = 0; ty < t->ch; ty++) {
    gint sy0 = (gint) ((gint64) ty * h / t->ch);
    gint sy1 = MAX (sy0 + 1, (gint) ((gint64) (ty + 1) * h / t->ch));
    guint8 *d = t->atlas + ((gsize) (y0 + ty) * t->aw + x0) * 4;
    for (gint tx = 0; tx < t->cw; tx++, d += 4) {
      gint sx0 = (gint) ((gint64) tx * w / t->cw);
      gint sx1 = MAX (sx0 + 1, (gint) ((gint64) (tx + 1) * w / t->cw));
      gdouble acc[4] = { 0 };
      /* at most 4x4 samples per thumbnail pixel: cheap, and smooth enough */
      const gint stx = MAX (1, (sx1 - sx0) / 4), sty = MAX (1, (sy1 - sy0) / 4);
      gint cnt = 0;
      for (gint sy = sy0; sy < sy1; sy += sty) {
        for (gint sx = sx0; sx < sx1; sx += stx, cnt++) {
          for (int c = 0; c < 4; c++) {
            if (im.d8)
              acc[c] += im.d8[(gsize) sy * im.stride + sx * 4 + c] / 255.0;
            else
              acc[c] += ((const guint16 *) ((const guint8 *) im.d16 +
                      (gsize) sy * im.stride))[sx * 4 + c] / 65535.0;
          }
        }
      }
      const gdouble n = cnt;
      for (int c = 0; c < 4; c++)
        d[c] = to_u8 ((gfloat) (acc[c] / n));
    }
  }
}

static void
thumbs_slot (Thumbs * t, gint slot, Img im, gint w, gint h)
{
  if (!t->on)
    return;
  for (gint i = 0; i < t->n; i++)
    if (t->slots[i] == slot)
      thumb_cell (t, i, im, w, h);
}

static GstFlowReturn
gst_cs_grade_graph_transform_frame (GstVideoFilter * filter,
    GstVideoFrame * inframe, GstVideoFrame * outframe)
{
  GstCsGradeGraph *self = GST_CS_GRADE_GRAPH (filter);
  const gint w = GST_VIDEO_FRAME_WIDTH (inframe);
  const gint h = GST_VIDEO_FRAME_HEIGHT (inframe);
  Img src = { GST_VIDEO_FRAME_PLANE_DATA (inframe, 0), NULL,
    GST_VIDEO_FRAME_PLANE_STRIDE (inframe, 0)
  };
  Img out = { GST_VIDEO_FRAME_PLANE_DATA (outframe, 0), NULL,
    GST_VIDEO_FRAME_PLANE_STRIDE (outframe, 0)
  };
  GgGraph *g;
  Img *slot;
  gint *slot_buf;
  gboolean *in_use;
  gboolean wrote_out = FALSE;
  gfloat *rows, *rin[GG_MAX_IN], *rout;
  Thumbs thumbs, probe;

  g_mutex_lock (&self->lock);
  g = gg_graph_ref (self->graph);
  g_mutex_unlock (&self->lock);

  slot = g_new0 (Img, g->n_slots);
  slot_buf = g_new (gint, g->n_slots);
  in_use = g_new0 (gboolean, g->n_ops + 1);
  rows = g_new (gfloat, (gsize) w * 4 * (GG_MAX_IN + 1));
  for (gint k = 0; k < GG_MAX_IN; k++)
    rin[k] = rows + (gsize) w * 4 * k;
  rout = rows + (gsize) w * 4 * GG_MAX_IN;
  slot[0] = src;
  gint md_w, md_h;
  gg_md_grid (w, h, &md_w, &md_h);

  memset (&thumbs, 0, sizeof (thumbs));
  {
    gboolean on;
    gint width;
    guint gen;
    g_mutex_lock (&self->lock);
    on = self->node_thumbs;
    width = self->node_thumb_width;
    gen = self->graph_gen;
    g_mutex_unlock (&self->lock);
    if (on && gg_thumbs_due (&self->thumb_clock, GST_BUFFER_PTS (inframe->buffer),
            gen, width)) {
      gint rows;
      thumbs.on = TRUE;
      thumbs.n = gg_thumb_entries (g, &thumbs.slots, &thumbs.ids);
      gg_thumb_geometry (w, h, width, thumbs.n, &thumbs.cw, &thumbs.ch,
          &thumbs.cols, &rows);
      thumbs.aw = thumbs.cw * thumbs.cols;
      thumbs.ah = thumbs.ch * rows;
      thumbs.atlas = g_malloc0 ((gsize) thumbs.aw * thumbs.ah * 4);
      thumbs_slot (&thumbs, 0, src, w, h);
    }
  }
  /* the node input probe (gstgradegraphcommon.h) */
  memset (&probe, 0, sizeof (probe));
  {
    gchar *node;
    gint width, ps;
    guint gen;
    g_mutex_lock (&self->lock);
    node = g_strdup (self->probe_node ? self->probe_node : "");
    width = self->probe_width;
    gen = self->graph_gen * 7919u + self->probe_gen;
    g_mutex_unlock (&self->lock);
    ps = gg_probe_slot (g, node);
    if (ps >= 0 && width > 0 && gg_thumbs_due (&self->probe_clock,
            GST_BUFFER_PTS (inframe->buffer), gen, width)) {
      probe.on = TRUE;
      probe.probe = TRUE;
      probe.n = 1;
      probe.cols = 1;
      probe.slots = g_new (gint, 1);
      probe.slots[0] = ps;
      probe.ids = node;
      node = NULL;
      gg_probe_geometry (w, h, width, &probe.cw, &probe.ch);
      probe.aw = probe.cw;
      probe.ah = probe.ch;
      probe.atlas = g_malloc0 ((gsize) probe.aw * probe.ah * 4);
      thumbs_slot (&probe, 0, src, w, h);
    }
    g_free (node);
  }
  /* Intermediate images are reused buffers: a slot takes a free buffer when
   * its op writes it and gives it back after the last op that reads it -
   * the same lifetime as gccgradegraph's pooled textures. */
  for (gint i = 0; i < g->n_ops; i++) {
    const GgOp *op = &g->ops[i];
    GgNode *n = &g->nodes[op->node];
    Img dst;

    slot_buf[op->out] = -1;
    if (i == g->n_ops - 1 && op->out == g->final_slot) {
      dst = out;
      wrote_out = TRUE;
    } else {
      gint b = 0;
      while (in_use[b])
        b++;
      in_use[b] = TRUE;
      slot_buf[op->out] = b;
      dst.d8 = NULL;
      dst.d16 = slot_buffer (self, b, (gsize) w * h * 4 * sizeof (guint16));
      dst.stride = (gsize) w * 4 * sizeof (guint16);
    }
    slot[op->out] = dst;

    if (op->kind >= GG_OP_MD_DOWN) {
      /* a grid never has more cells than the frame has pixels */
      gfloat *grid = (gfloat *) dst.d16;
      if (op->kind == GG_OP_MD_DOWN)
        md_down (slot[op->in[0]], w, h, grid, md_w, md_h, rin[0]);
      else
        md_blur ((const gfloat *) slot[op->in[0]].d16, grid, md_w, md_h,
            op->kind == GG_OP_MD_BLUR_V);
    }
    for (gint y = 0; y < h && op->kind < GG_OP_MD_DOWN; y++) {
      const gint n_rows = op->kind == GG_OP_CORRECTOR ? 1 : op->n_in;
      for (gint k = 0; k < n_rows; k++)
        load_row (slot[op->in[k]], y, w, rin[k]);
      switch (op->kind) {
        case GG_OP_CORRECTOR:
          if (op->n_in > 1)
            md_row (n->md, (const gfloat *) slot[op->in[1]].d16, md_w, md_h,
                ((gfloat) y + 0.5f) / (gfloat) h, rin[0], rin[1], w);
          op_corrector (n, rin[0], rin[op->n_in > 1 ? 1 : 0], rout, w,
              ((gfloat) y + 0.5f) / (gfloat) h, (gfloat) w / (gfloat) h);
          break;
        case GG_OP_LUT3D:
          if (n->lut)
            op_lut (n, rin[0], rout, w);
          else
            memcpy (rout, rin[0], sizeof (gfloat) * w * 4);
          break;
        case GG_OP_COMPOSITE:
          op_composite (n, rin[0], rin[1], rout, w,
              ((gfloat) y + 0.5f) / (gfloat) h, (gfloat) w / (gfloat) h);
          break;
        default:
          op_mix (op, n, rin, rout, w);
          break;
      }
      store_row (dst, y, w, rout);
    }
    thumbs_slot (&thumbs, op->out, dst, w, h);
    thumbs_slot (&probe, op->out, dst, w, h);

    for (gint k = 0; k < op->n_in; k++) {
      gint s = op->in[k];
      if (s != 0 && g->last_use[s] == i && slot_buf[s] >= 0) {
        in_use[slot_buf[s]] = FALSE;
        slot_buf[s] = -1;
      }
    }
  }
  if (!wrote_out) {
    for (gint y = 0; y < h; y++) {
      load_row (slot[g->final_slot], y, w, rout);
      store_row (out, y, w, rout);
    }
  }

  if (thumbs.on) {
    gg_thumb_post (GST_ELEMENT (self), thumbs.ids, thumbs.n, thumbs.cols,
        thumbs.cw, thumbs.ch, GST_BUFFER_PTS (inframe->buffer),
        gst_buffer_new_wrapped (thumbs.atlas,
            (gsize) thumbs.aw * thumbs.ah * 4));
    g_free (thumbs.slots);
    g_free (thumbs.ids);
  }
  if (probe.on) {
    gg_probe_post (GST_ELEMENT (self), probe.ids, probe.aw, probe.ah,
        GST_BUFFER_PTS (inframe->buffer),
        gst_buffer_new_wrapped (probe.atlas, (gsize) probe.aw * probe.ah * 4));
    g_free (probe.slots);
    g_free (probe.ids);
  }
  g_free (rows);
  g_free (slot);
  g_free (slot_buf);
  g_free (in_use);
  gg_graph_unref (g);
  return GST_FLOW_OK;
}

static gboolean
gst_cs_grade_graph_stop (GstBaseTransform * trans)
{
  GstCsGradeGraph *self = GST_CS_GRADE_GRAPH (trans);
  for (gint k = 0; k < self->n_slot_bufs; k++)
    g_free (self->slots[k]);
  g_free (self->slots);
  self->slots = NULL;
  self->n_slot_bufs = 0;
  self->slot_size = 0;
  memset (&self->thumb_clock, 0, sizeof (self->thumb_clock));
  memset (&self->probe_clock, 0, sizeof (self->probe_clock));
  return TRUE;
}

static void
gst_cs_grade_graph_set_graph (GstCsGradeGraph * self, const gchar * s)
{
  GgGraph *g, *old;
  gchar *warn = NULL;

  g_mutex_lock (&self->lock);
  if (g_strcmp0 (s, self->graph_str) == 0) {
    g_mutex_unlock (&self->lock);
    return;
  }
  g_mutex_unlock (&self->lock);

  g = gg_graph_new (s);
  if (!g->valid)
    warn = g_strdup_printf ("invalid grade graph (%s): the grade passes the "
        "picture through", g->error);
  else if (g->warnings->len)
    warn = g_strdup ((const gchar *) g_ptr_array_index (g->warnings, 0));

  g_mutex_lock (&self->lock);
  g_free (self->graph_str);
  self->graph_str = g_strdup (s);
  old = self->graph;
  self->graph = g;
  self->graph_gen++;
  if (warn && g_strcmp0 (warn, self->last_warning) != 0) {
    g_warning ("gcsgradegraph %s: %s", GST_OBJECT_NAME (self), warn);
    g_free (self->last_warning);
    self->last_warning = warn;
    warn = NULL;
  } else if (!warn) {
    g_free (self->last_warning);
    self->last_warning = NULL;
  }
  g_mutex_unlock (&self->lock);
  g_free (warn);
  gg_graph_unref (old);
}

static void
gst_cs_grade_graph_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstCsGradeGraph *self = GST_CS_GRADE_GRAPH (object);

  switch (prop_id) {
    case PROP_GRAPH:
      gst_cs_grade_graph_set_graph (self, g_value_get_string (value));
      break;
    case PROP_NODE_THUMBS:
      g_mutex_lock (&self->lock);
      self->node_thumbs = g_value_get_boolean (value);
      self->graph_gen++;
      g_mutex_unlock (&self->lock);
      break;
    case PROP_PROBE_NODE:
      g_mutex_lock (&self->lock);
      g_free (self->probe_node);
      self->probe_node = g_value_dup_string (value);
      self->probe_gen++;
      g_mutex_unlock (&self->lock);
      break;
    case PROP_PROBE_WIDTH:
      g_mutex_lock (&self->lock);
      self->probe_width = g_value_get_int (value);
      self->probe_gen++;
      g_mutex_unlock (&self->lock);
      break;
    case PROP_NODE_THUMB_WIDTH:
      g_mutex_lock (&self->lock);
      self->node_thumb_width = g_value_get_int (value);
      g_mutex_unlock (&self->lock);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
}

static void
gst_cs_grade_graph_get_property (GObject * object, guint prop_id,
    GValue * value, GParamSpec * pspec)
{
  GstCsGradeGraph *self = GST_CS_GRADE_GRAPH (object);

  switch (prop_id) {
    case PROP_GRAPH:
      g_mutex_lock (&self->lock);
      g_value_set_string (value, self->graph_str);
      g_mutex_unlock (&self->lock);
      break;
    case PROP_NODE_THUMBS:
      g_value_set_boolean (value, self->node_thumbs);
      break;
    case PROP_NODE_THUMB_WIDTH:
      g_value_set_int (value, self->node_thumb_width);
      break;
    case PROP_PROBE_NODE:
      g_mutex_lock (&self->lock);
      g_value_set_string (value, self->probe_node);
      g_mutex_unlock (&self->lock);
      break;
    case PROP_PROBE_WIDTH:
      g_value_set_int (value, self->probe_width);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
}

static void
gst_cs_grade_graph_finalize (GObject * object)
{
  GstCsGradeGraph *self = GST_CS_GRADE_GRAPH (object);

  gst_cs_grade_graph_stop (GST_BASE_TRANSFORM (object));
  gg_graph_unref (self->graph);
  g_free (self->graph_str);
  g_free (self->probe_node);
  g_free (self->last_warning);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_cs_grade_graph_parent_class)->finalize (object);
}

static void
gst_cs_grade_graph_class_init (GstCsGradeGraphClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstVideoFilterClass *vf_class = GST_VIDEO_FILTER_CLASS (klass);

  gobject_class->set_property = gst_cs_grade_graph_set_property;
  gobject_class->get_property = gst_cs_grade_graph_get_property;
  gobject_class->finalize = gst_cs_grade_graph_finalize;

  g_object_class_install_property (gobject_class, PROP_GRAPH,
      g_param_spec_string ("graph", "Graph",
          "The grade's node graph as JSON: {\"nodes\":[...],\"links\":[...]} "
          "(see gstgradegraphcommon.h). Empty = passthrough.", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_NODE_THUMBS,
      g_param_spec_boolean ("node-thumbs", "Node thumbnails",
          "Post a \"gcs-node-thumbs\" element message with a small picture "
          "of the source and of every node's output (rate-limited, see "
          "gstgradegraphcommon.h)", FALSE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_NODE_THUMB_WIDTH,
      g_param_spec_int ("node-thumb-width", "Node thumbnail width",
          "Width of one node thumbnail (height by the frame's aspect)", 8,
          GG_THUMB_MAX_WIDTH, 128, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_PROBE_NODE,
      g_param_spec_string ("probe-node", "Probe node",
          "Post this node's INPUT picture as \"gcs-node-probe\" messages "
          "(Colour tab qualifier picker / Highlight); \"\" = off", "",
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_PROBE_WIDTH,
      g_param_spec_int ("probe-width", "Probe width",
          "Width of the probe picture (at most the frame width)", 8,
          GG_PROBE_MAX_WIDTH, 960, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "Colour grade node graph (CPU)", "Filter/Effect/Video",
      "A colour grade: corrector and 3D LUT nodes connected by serial, "
      "parallel and layer mixer links, on the CPU (twin of gccgradegraph)",
      "GPU Cine Studio");

  GST_BASE_TRANSFORM_CLASS (klass)->stop =
      GST_DEBUG_FUNCPTR (gst_cs_grade_graph_stop);
  vf_class->transform_frame =
      GST_DEBUG_FUNCPTR (gst_cs_grade_graph_transform_frame);
}

static void
gst_cs_grade_graph_init (GstCsGradeGraph * self)
{
  g_mutex_init (&self->lock);
  self->graph = gg_graph_new (NULL);
  self->node_thumb_width = 128;
  self->probe_node = g_strdup ("");
  self->probe_width = 960;
}

gboolean
gst_cs_grade_graph_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_cs_grade_graph_debug, "gcsgradegraph", 0,
      "CPU colour grade node graph");
  return gst_element_register (NULL, "gcsgradegraph", GST_RANK_NONE,
      GST_TYPE_CS_GRADE_GRAPH);
}
