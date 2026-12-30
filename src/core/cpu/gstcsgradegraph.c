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
#include "gstcut.h"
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
  PROP_BYPASS_EMPTY,
  PROP_TIME_OFFSET,
};

struct _GstCsGradeGraph
{
  GstVideoFilter parent;

  GMutex lock;
  gboolean bypass_empty;        /* no nodes: hand the buffers through */
  gint64 time_offset;           /* ns: media time of stream time 0 */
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
  GstBuffer *cut;               /* of the frame being made, for transform () */
  guint8 **slots;
  gint n_slot_bufs;
  gsize slot_size;
  GgObjCache obj_cache;
  gint first;                   /* the next picture follows a seek (atomic) */
  gboolean is_first;            /* this one did (rendering thread) */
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
  gboolean key;                 /* a key: d16 holds w x h floats */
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
op_corrector (GgNode * n, const gfloat * src, const gfloat * in,
    const gfloat * key, gfloat * out, gint w, gfloat v, gfloat ar)
{
  const gboolean matte = (key || gg_matte_active (&n->matte)) && !n->deferred;
  const gboolean finish = matte || (n->mode != GG_BLEND_NORMAL && !n->deferred);
  const gfloat *t = corrector_table (n);
  const gfloat sat = n->k.saturation;
  const gboolean mid = gcc_grade_has_mid (&n->k);
  const gboolean boost = n->k.use_boost > 0.5f;
  const gboolean mix = n->k.use_mix > 0.5f;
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
    if (mix) {
      gfloat y[3] = { r, g, b };
      gcc_grade_mix (&n->k, y);
      r = y[0];
      g = y[1];
      b = y[2];
    }
    const gfloat cr = r, cg = g, cb = b;        /* before the clamp */
    r = CLAMP (r, 0.0f, 1.0f);
    g = CLAMP (g, 0.0f, 1.0f);
    b = CLAMP (b, 0.0f, 1.0f);
    if (n->use_curves) {
      gfloat y[3] = { r, g, b };
      gcc_grade_curves (&n->k, n->curve_table, y);
      r = y[0];
      g = y[1];
      b = y[2];
    }
    if (clip) {
      r = gcc_grade_clip (&n->k, 0, r, cr);
      g = gcc_grade_clip (&n->k, 1, g, cg);
      b = gcc_grade_clip (&n->k, 2, b, cb);
    }
    if (finish) {
      gfloat y[3] = { r, g, b };
      gg_node_finish (n, matte, key ? key + x : NULL, src, y,
          ((gfloat) x + 0.5f) / (gfloat) w, v, ar);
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
    const gfloat * key, gfloat * out, gint w, gfloat v, gfloat ar)
{
  const gboolean matte = key || gg_matte_active (&n->matte);
  for (gint x = 0; x < w; x++, src += 4, in += 4, out += 4) {
    for (int c = 0; c < 3; c++)
      out[c] = in[c];
    out[3] = src[3];
    gg_node_finish (n, matte, key ? key + x : NULL, src, out,
        ((gfloat) x + 0.5f) / (gfloat) w, v, ar);
  }
}

/* A Media node's picture; a transparent pixel is black. */
static void
op_media (const GgNode * n, Img dst, gint w, gint h)
{
  GgFxPass p;
  const GccPicLevel *l = &n->pic->lev[gg_media_pass (n, w, h, &p)];
  gfloat *row = g_new (gfloat, (gsize) w * 4);
  for (gint y = 0; y < h; y++) {
    for (gint x = 0; x < w; x++) {
      gfloat u, v, fx, fy, o[4], *t = row + x * 4;
      gint x0, x1, y0, y1;
      const gfloat k = gg_fx_picture (&p, ((gfloat) x + 0.5f) / (gfloat) w,
          ((gfloat) y + 0.5f) / (gfloat) h, &u, &v);
      memset (t, 0, sizeof (gfloat) * 4);
      if (k <= 0.0f)
        continue;
      md_tap (u, l->w, &x0, &x1, &fx);
      md_tap (v, l->h, &y0, &y1, &fy);
      const guint8 *a = l->px + (gsize) y0 * l->w * 4;
      const guint8 *b = l->px + (gsize) y1 * l->w * 4;
      for (gint c = 0; c < 4; c++) {
        const gfloat q = a[x0 * 4 + c] + (a[x1 * 4 + c] - a[x0 * 4 + c]) * fx;
        const gfloat r = b[x0 * 4 + c] + (b[x1 * 4 + c] - b[x0 * 4 + c]) * fx;
        o[c] = (q + (r - q) * fy) / 255.0f * k;
      }
      for (gint c = 0; c < 3 && o[3] > 0.0f; c++)
        t[c] = o[c] / o[3];
      t[3] = o[3];
    }
    store_row (dst, y, w, row);
  }
  g_free (row);
}

static void
op_mix (const GgOp * op, const GgNode * n, gfloat ** in, gfloat * out, gint w)
{
  if (op->kind == GG_OP_LAYER && op->w[0] > 0.5f) {     /* with alphas */
    memcpy (out, in[0], sizeof (gfloat) * w * 4);
    for (gint k = 1; k < op->n_in; k++)
      for (gint x = 0; x < w; x++)
        gg_blend_over (n->mode, n->opacity, out + x * 4, in[k] + x * 4);
    return;
  }
  for (gint x = 0; x < w; x++) {
    const gsize o = (gsize) x * 4;
    gfloat y[3];
    if (op->kind == GG_OP_SUM) {
      for (int c = 0; c < 3; c++)
        y[c] = in[0][o + c] * op->w[0];
      for (gint k = 1; k < op->n_in; k++)
        for (int c = 0; c < 3; c++)
          y[c] = y[c] + in[k][o + c] * op->w[k];
    } else if (op->kind == GG_OP_CHANNELS) {
      for (int c = 0; c < 3; c++)
        y[c] = op->w[0] > 2.5f ? in[c][o + c] * op->w[c + 1]
            : in[0][o + (int) op->w[0]];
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

/* ------------------------------------------------------------------ keys
 * GG_OP_KEY: the passes planned by gstgradekeycommon.h on float planes; taps
 * outside the picture take its edge, as the GPU's textures do. */

static inline const gfloat *
plane_row (const gfloat * p, gint w, gint h, gint y)
{
  return p + (gsize) CLAMP (y, 0, h - 1) * w;
}

static void
key_blur (const GgKeyPass * p, const gfloat * in, gfloat * out, gint w, gint h)
{
  gfloat *pad = p->dx ? g_new (gfloat, w + 2 * GG_BLUR_TAPS * p->dx) : NULL;
  for (gint y = 0; y < h; y++, out += w) {
    const gfloat *c = plane_row (in, w, h, y);
    if (pad) {
      const gint e = GG_BLUR_TAPS * p->dx;
      for (gint x = 0; x < e; x++) {
        pad[x] = c[0];
        pad[e + w + x] = c[w - 1];
      }
      memcpy (pad + e, c, sizeof (gfloat) * w);
      c = pad + e;
    }
    for (gint x = 0; x < w; x++)
      out[x] = c[x] * p->w[0];
    for (gint i = 1; i <= GG_BLUR_TAPS; i++) {
      const gfloat *a = pad ? c + i * p->dx : plane_row (in, w, h,
          y + i * p->dy);
      const gfloat *b = pad ? c - i * p->dx : plane_row (in, w, h,
          y - i * p->dy);
      const gfloat k = p->w[i];
      for (gint x = 0; x < w; x++)
        out[x] += (a[x] + b[x]) * k;
    }
  }
  g_free (pad);
}

static void
key_edge (const GgKeyPass * p, const gfloat * in, const gfloat * lum,
    gfloat * out, gint w, gint h)
{
  /* the luma weight as a table: exp () per tap would cost most of the key */
  enum { STEPS = 4096 };
  gfloat *range = g_new (gfloat, STEPS + 1);
  gfloat space[2 * GG_BLUR_TAPS + 1];
  for (gint i = 0; i <= STEPS; i++) {
    const gfloat e = (gfloat) i / STEPS * 12.5f;
    range[i] = expf (-e * e * 0.5f);
  }
  for (gint i = -GG_BLUR_TAPS; i <= GG_BLUR_TAPS; i++)
    space[i + GG_BLUR_TAPS] = expf (-(gfloat) (i * i) / 18.0f);
  for (gint y = 0; y < h; y++) {
    const gfloat *kr[2 * GG_BLUR_TAPS + 1], *lr[2 * GG_BLUR_TAPS + 1];
    for (gint i = -GG_BLUR_TAPS; i <= GG_BLUR_TAPS; i++) {
      kr[i + GG_BLUR_TAPS] = plane_row (in, w, h, y + i * p->dy);
      lr[i + GG_BLUR_TAPS] = plane_row (lum, w, h, y + i * p->dy);
    }
    for (gint x = 0; x < w; x++) {
      const gfloat l0 = lr[GG_BLUR_TAPS][x], k = kr[GG_BLUR_TAPS][x];
      gfloat s = 0.0f, ws = 0.0f;
      for (gint i = -GG_BLUR_TAPS; i <= GG_BLUR_TAPS; i++) {
        const gint sx = CLAMP (x + i * p->dx, 0, w - 1);
        const gfloat e = fabsf (lr[i + GG_BLUR_TAPS][sx] - l0) * STEPS + 0.5f;
        const gfloat g = space[i + GG_BLUR_TAPS]
            * (e < STEPS ? range[(gint) e] : range[STEPS]);
        s += kr[i + GG_BLUR_TAPS][sx] * g;
        ws += g;
      }
      out[(gsize) y * w + x] = k + (s / ws - k) * p->p[0];
    }
  }
  g_free (range);
}

static void
key_tap3 (const GgKeyPass * p, const gfloat * in, gfloat * out, gint w, gint h)
{
  for (gint y = 0; y < h; y++, out += w) {
    const gfloat *c = plane_row (in, w, h, y);
    const gfloat *a = plane_row (in, w, h, y + p->dy);
    const gfloat *b = plane_row (in, w, h, y - p->dy);
    for (gint x = 0; x < w; x++) {
      const gfloat va = a[CLAMP (x + p->dx, 0, w - 1)];
      const gfloat vb = b[CLAMP (x - p->dx, 0, w - 1)];
      if (p->kind == GG_KP_EXTREME) {
        out[x] = p->p[0] > 0.0f ? MAX (c[x], MAX (va, vb))
            : MIN (c[x], MIN (va, vb));
      } else {                  /* GG_KP_MEDIAN */
        const gint l = CLAMP (x - p->dx, 0, w - 1),
            r = CLAMP (x + p->dx, 0, w - 1);
        gfloat v[9] = { a[l], a[x], a[r], c[l], c[x], c[r], b[l], b[x], b[r] };
        out[x] = c[x] + (gg_kmedian (v) - c[x]) * p->p[0];
      }
    }
  }
}

static void
op_key (const GgNode * n, Img src, const gfloat * kin, gfloat * out, gint w,
    gint h, gfloat * row)
{
  const gsize size = (gsize) w * h;
  const gfloat ar = (gfloat) w / (gfloat) h;
  GgKeyPass passes[GG_KEY_MAX_PASSES];
  gint last[GG_KEY_MAX_PASSES];
  gfloat *buf[GG_KEY_MAX_PASSES] = { NULL };
  const gint np = gg_key_passes (&n->matte, &n->key, kin != NULL, w, h, passes);
  gfloat *img = NULL, *lum = NULL;      /* 3 planes of the input; its luma */

  gg_key_last_use (passes, np, last);
  if (n->matte.qual > 0) {
    img = g_new (gfloat, size * 3);
    lum = g_new (gfloat, size);
    for (gint y = 0; y < h; y++) {
      load_row (src, y, w, row);
      for (gint x = 0; x < w; x++) {
        const gsize o = (gsize) y * w + x;
        for (gint c = 0; c < 3; c++)
          img[c * size + o] = row[x * 4 + c];
        lum[o] = 0.2126f * row[x * 4] + 0.7152f * row[x * 4 + 1]
            + 0.0722f * row[x * 4 + 2];
      }
    }
  }
  for (gint i = 0; i < np; i++) {
    const GgKeyPass *p = &passes[i];
    const gfloat *a = p->in >= 0 ? buf[p->in] : p->in == GG_KIN_KEY ? kin : img;
    const gfloat *b = p->in2 >= 0 ? buf[p->in2] : p->in2 == GG_KIN_KEY ? kin
        : lum;
    /* the pre-filter's passes (before the qualifier's) have three planes */
    gboolean rgb = FALSE;
    gfloat *d;
    for (gint j = i + 1; j < np && p->kind == GG_KP_BLUR && !rgb; j++)
      rgb = passes[j].kind == GG_KP_QUAL;
    d = i == np - 1 ? out : (buf[i] = g_new (gfloat, rgb ? size * 3 : size));
    switch (p->kind) {
      case GG_KP_BLUR:
        for (gint c = 0; c < (rgb ? 3 : 1); c++)
          key_blur (p, a + c * size, d + c * size, w, h);
        break;
      case GG_KP_QUAL:
        for (gsize o = 0; o < size; o++) {
          const gfloat c[3] = { a[o], a[size + o], a[2 * size + o] };
          const gfloat q = gg_kclamp ((gg_mqual (&n->matte, c)
                  - n->matte.clip_lo) * n->matte.clip_k);
          d[o] = n->matte.invert ? 1.0f - q : q;
        }
        break;
      case GG_KP_MEDIAN:
      case GG_KP_EXTREME:
        key_tap3 (p, a, d, w, h);
        break;
      case GG_KP_CLEAN:
        for (gsize o = 0; o < size; o++)
          d[o] = gg_kclean (a[o], b[o], p->p);
        break;
      case GG_KP_RATIO:
        for (gsize o = 0; o < size; o++)
          d[o] = gg_kratio (a[o], p->p[0]);
        break;
      case GG_KP_TONE:
        for (gsize o = 0; o < size; o++)
          d[o] = gg_ktone (a[o], b[o], p->p);
        break;
      case GG_KP_EDGE:
        key_edge (p, a, b, d, w, h);
        break;
      case GG_KP_FINAL:
        for (gint y = 0; y < h; y++)
          for (gint x = 0; x < w; x++) {
            const gsize o = (gsize) y * w + x;
            d[o] = gg_kfinal (&n->matte, &n->key, n->matte.qual > 0 ? a[o]
                : 1.0f, kin != NULL, kin ? b[o] : 0.0f,
                ((gfloat) x + 0.5f) / (gfloat) w,
                ((gfloat) y + 0.5f) / (gfloat) h, ar);
          }
        break;
    }
    if (p->in >= 0 && last[p->in] == i)
      g_clear_pointer (&buf[p->in], g_free);
    if (p->in2 >= 0 && last[p->in2] == i)
      g_clear_pointer (&buf[p->in2], g_free);
  }
  for (gint i = 0; i < np; i++)
    g_free (buf[i]);
  g_free (img);
  g_free (lum);
}

/* ---------------------------------------------------------------- effects
 * GG_OP_FX: the passes planned by gstgradefxcommon.h on RGBA float pictures,
 * rounded to 16 bits where the GPU's textures are. */

typedef struct
{
  gfloat *d;
  gint w, h;
} FxImg;

static inline gfloat
fx_u16 (gfloat v)
{
  return (gfloat) (gint) (gg_kclamp (v) * 65535.0f + 0.5f) / 65535.0f;
}

/* The whole input as floats, multiplied by its alpha when asked. */
static FxImg
fx_load (Img src, gint w, gint h, gboolean prem)
{
  FxImg o = { g_new (gfloat, (gsize) w * h * 4), w, h };
  for (gint y = 0; y < h; y++) {
    gfloat *r = o.d + (gsize) y * w * 4;
    load_row (src, y, w, r);
    for (gint x = 0; prem && x < w; x++)
      for (gint c = 0; c < 3; c++)
        r[x * 4 + c] *= r[x * 4 + 3];
  }
  return o;
}

/* The picture `in` in another size (GL_LINEAR), one row. */
static void
fx_scale_row (FxImg in, gint y, gint h, gint w, const gint * x0,
    const gint * x1, const gfloat * fx, gfloat * out)
{
  gint y0, y1;
  gfloat fy;
  if (in.w == w && in.h == h) {
    memcpy (out, in.d + (gsize) y * w * 4, sizeof (gfloat) * w * 4);
    return;
  }
  md_tap (((gfloat) y + 0.5f) / (gfloat) h, in.h, &y0, &y1, &fy);
  const gfloat *a = in.d + (gsize) y0 * in.w * 4;
  const gfloat *b = in.d + (gsize) y1 * in.w * 4;
  for (gint x = 0; x < w; x++, out += 4) {
    const gfloat *a0 = a + x0[x], *a1 = a + x1[x];
    const gfloat *b0 = b + x0[x], *b1 = b + x1[x];
    for (gint c = 0; c < 4; c++) {
      const gfloat t = a0[c] + (a1[c] - a0[c]) * fx[x];
      const gfloat u = b0[c] + (b1[c] - b0[c]) * fx[x];
      out[c] = t + (u - t) * fy;
    }
  }
}

static void
fx_gauss (const GgFxPass * p, FxImg in, FxImg out)
{
  const gint w = in.w, h = in.h, e = GG_FX_TAPS;
  gfloat *pad = p->dx > 0.0f ? g_new (gfloat, (gsize) (w + 2 * e) * 4) : NULL;
  for (gint y = 0; y < h; y++) {
    const gfloat *c = in.d + (gsize) y * w * 4;
    gfloat *o = out.d + (gsize) y * w * 4;
    if (pad) {
      for (gint x = 0; x < e; x++) {
        memcpy (pad + x * 4, c, sizeof (gfloat) * 4);
        memcpy (pad + (e + w + x) * 4, c + (w - 1) * 4, sizeof (gfloat) * 4);
      }
      memcpy (pad + e * 4, c, sizeof (gfloat) * w * 4);
      c = pad + e * 4;
    }
    for (gint x = 0; x < w * 4; x++)
      o[x] = c[x] * p->g[0];
    for (gint i = 1; i <= GG_FX_TAPS; i++) {
      const gfloat *a = pad ? c + i * 4 : in.d + (gsize) MIN (y + i, h - 1) * w * 4;
      const gfloat *b = pad ? c - i * 4 : in.d + (gsize) MAX (y - i, 0) * w * 4;
      const gfloat k = p->g[i];
      for (gint x = 0; x < w * 4; x++)
        o[x] += (a[x] + b[x]) * k;
    }
    for (gint x = 0; x < w * 4; x++)
      o[x] = fx_u16 (o[x]);
  }
  g_free (pad);
}

/* GL_LINEAR in one point */
static inline void
fx_tap (FxImg in, gfloat u, gfloat v, gfloat * out)
{
  gint x0, x1, y0, y1;
  gfloat fx, fy;
  md_tap (u, in.w, &x0, &x1, &fx);
  md_tap (v, in.h, &y0, &y1, &fy);
  const gfloat *a = in.d + (gsize) y0 * in.w * 4;
  const gfloat *b = in.d + (gsize) y1 * in.w * 4;
  for (gint c = 0; c < 4; c++) {
    const gfloat t = a[x0 * 4 + c] + (a[x1 * 4 + c] - a[x0 * 4 + c]) * fx;
    const gfloat s = b[x0 * 4 + c] + (b[x1 * 4 + c] - b[x0 * 4 + c]) * fx;
    out[c] = t + (s - t) * fy;
  }
}

/* The mean of a cell: 4 x 4 taps around (u, v) */
static void
fx_cell (const GgFxPass * p, FxImg in, gfloat u, gfloat v, gfloat * out)
{
  out[0] = out[1] = out[2] = out[3] = 0.0f;
  for (gint j = 0; j < 4; j++)
    for (gint i = 0; i < 4; i++) {
      gfloat t[4];
      fx_tap (in, u + (((gfloat) i + 0.5f) / 4.0f - 0.5f) * p->p[0],
          v + (((gfloat) j + 0.5f) / 4.0f - 0.5f) * p->p[1], t);
      for (gint c = 0; c < 4; c++)
        out[c] += t[c] / 16.0f;
    }
}

static void
fx_unpremultiply (gfloat * r, gint w)
{
  for (gint x = 0; x < w; x++, r += 4)
    for (gint c = 0; c < 3; c++)
      r[c] = r[3] > 0.0f ? r[c] / r[3] : 0.0f;
}

static void
op_fx (const GgFx * f, gdouble time, Img src, Img dst, gint w, gint h)
{
  GgFxPass passes[GG_FX_MAX_PASSES];
  gint last[GG_FX_MAX_PASSES];
  FxImg buf[GG_FX_MAX_PASSES] = { {NULL, 0, 0} };
  const gint np = gg_fx_passes (f, w, h, time, passes);
  gfloat *row = g_new (gfloat, (gsize) w * 4 * 3);
  gfloat *row2 = row + (gsize) w * 4, *rout = row2 + (gsize) w * 4;
  gint *x0 = g_new (gint, (gsize) w * 2), *x1 = x0 + w;
  gfloat *fx = g_new (gfloat, w);

  gg_fx_last_use (passes, np, last);
  for (gint i = 0; i < np; i++) {
    const GgFxPass *p = &passes[i];
    const gboolean final = i == np - 1;
    /* the two that are read once per pixel at its own place come by rows */
    const gboolean rows = p->in == GG_FX_SRC && p->kind != GG_FP_GAUSS
        && p->kind != GG_FP_MOSAIC && p->kind != GG_FP_PLACE && p->w == w && p->h == h;
    const FxImg in = p->in >= 0 ? buf[p->in] : rows ? (FxImg) { NULL, w, h }
        : fx_load (src, w, h, p->prem > 0.5f);
    const FxImg in2 = p->in2 >= 0 ? buf[p->in2] : in;
    if (!final)
      buf[i] = (FxImg) { g_new (gfloat, (gsize) p->w * p->h * 4), p->w, p->h };
    if (p->kind == GG_FP_GAUSS) {
      fx_gauss (p, in, buf[i]);
    } else {
      const FxImg from = p->in2 != p->in ? in2 : in;
      gint cy = G_MININT;
      for (gint x = 0; x < p->w; x++) {
        md_tap (((gfloat) x + 0.5f) / (gfloat) p->w, from.w, &x0[x], &x1[x],
            &fx[x]);
        x0[x] *= 4;
        x1[x] *= 4;
      }
      for (gint y = 0; y < p->h; y++) {
        const gfloat v = ((gfloat) y + 0.5f) / (gfloat) p->h;
        gfloat *o = final ? rout : buf[i].d + (gsize) y * p->w * 4;
        if (p->kind == GG_FP_MOSAIC) {
          const gint c = (gint) floorf ((v - 0.5f) / p->p[1] + 0.001f);
          gint cx = G_MININT;
          for (gint x = 0; x < w && c != cy; x++) {     /* a new row of cells */
            const gint k = (gint) floorf ((((gfloat) x + 0.5f) / (gfloat) w
                    - 0.5f) / p->p[0] + 0.001f);
            if (k != cx)
              fx_cell (p, in, ((gfloat) k + 0.5f) * p->p[0] + 0.5f,
                  ((gfloat) c + 0.5f) * p->p[1] + 0.5f, &o[x * 4]);
            else
              memcpy (&o[x * 4], &o[x * 4 - 4], sizeof (gfloat) * 4);
            cx = k;
          }
          if (c != cy)
            fx_unpremultiply (o, w);
          cy = c;
        } else if (p->kind == GG_FP_PLACE) {
          for (gint x = 0; x < w; x++) {
            gfloat iu, iv;
            const gfloat k = gg_fx_place (p, ((gfloat) x + 0.5f) / (gfloat) w,
                v, &iu, &iv);
            memset (&o[x * 4], 0, sizeof (gfloat) * 4);
            if (k > 0.0f)
              fx_tap (in, iu, iv, &o[x * 4]);
            for (gint c = 0; c < 4; c++)
              o[x * 4 + c] *= k;
          }
          fx_unpremultiply (o, w);
        } else {
          const gfloat *a = row, *b = row;
          if (rows)
            load_row (src, y, w, row);
          else
            fx_scale_row (in, y, p->h, p->w, x0, x1, fx, row);
          if (p->in2 != p->in) {
            fx_scale_row (in2, y, p->h, p->w, x0, x1, fx, row2);
            b = row2;
          }
          if (p->kind == GG_FP_COPY)
            memcpy (o, a, sizeof (gfloat) * p->w * 4);
          else
            for (gint x = 0; x < p->w; x++)
              gg_fx_pixel (p, a + x * 4, b + x * 4,
                  ((gfloat) x + 0.5f) / (gfloat) p->w, v, o + x * 4);
          if (p->unprem > 0.5f)
            fx_unpremultiply (o, p->w);
        }
        if (final)
          store_row (dst, y, w, o);
        else
          for (gint x = 0; x < p->w * 4; x++)
            o[x] = fx_u16 (o[x]);
      }
    }
    if (p->in < 0)
      g_free (in.d);
    for (gint s = 0; s < 2; s++) {
      const gint k = s ? p->in2 : p->in;
      if (k >= 0 && last[k] == i)
        g_clear_pointer (&buf[k].d, g_free);
    }
  }
  for (gint i = 0; i < np; i++)
    g_free (buf[i].d);
  g_free (row);
  g_free (x0);
  g_free (fx);
}

static void
op_keymix (const GgOp * op, const Img * slot, gfloat * out, gsize size)
{
  for (gsize o = 0; o < size; o++) {
    gfloat k = 0.0f;
    for (gint i = 0; i < op->n_in; i++)
      k = gg_kmix (k, ((const gfloat *) slot[op->in[i]].d16)[o],
          op->w[i] < 0.0f ? 0 : (gint) op->w[i], i == 0);
    out[o] = k;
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
            if (im.key)
              acc[c] += c == 3 ? 1.0 : gg_kclamp (((const gfloat *) im.d16)
                  [(gsize) sy * w + sx]);
            else if (im.d8)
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

/* The graph's work on one picture. again: the part cut out of the same frame
 * (gstcut.h) goes through an element after the grade. *cut: what this graph
 * cuts out, RGBA, transfer full; NULL when it does not. */
static void
gst_cs_grade_graph_run (GstCsGradeGraph * self, GstBuffer * inbuf, Img src,
    Img out, gint w, gint h, gboolean again, GstBuffer ** cut)
{
  GstVideoFilter *filter = GST_VIDEO_FILTER (self);
  GstMapInfo cut_map;
  GgGraph *g, *base;
  gint64 offset;
  gdouble t;
  Img *slot;
  gint *slot_buf;
  gboolean *in_use;
  gboolean wrote_out = FALSE;
  gfloat *rows, *rin[GG_MAX_IN], *rout;
  Thumbs thumbs, probe;

  g_mutex_lock (&self->lock);
  base = gg_graph_ref (self->graph);
  offset = self->time_offset;
  g_mutex_unlock (&self->lock);
  t = gg_media_time (&GST_BASE_TRANSFORM (filter)->segment,
      GST_BUFFER_PTS (inbuf), offset);
  g = gg_graph_at (base, t);
  gg_graph_unref (base);
  if (!again)
    self->is_first =
        g_atomic_int_compare_and_exchange (&self->first, TRUE, FALSE);
  gg_objects_at (g, &self->obj_cache, t, self->is_first, w, h);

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
    on = self->node_thumbs && !again;
    width = self->node_thumb_width;
    gen = self->graph_gen;
    g_mutex_unlock (&self->lock);
    if (on && gg_thumbs_due (&self->thumb_clock, GST_ELEMENT (self),
              self->is_first, GST_BUFFER_PTS (inbuf),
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
    gint width, ps, pk;
    guint gen;
    g_mutex_lock (&self->lock);
    node = g_strdup (self->probe_node ? self->probe_node : "");
    width = self->probe_width;
    gen = self->graph_gen * 7919u + self->probe_gen;
    g_mutex_unlock (&self->lock);
    ps = gg_probe_slot (g, node, &pk);
    if (!again && ps >= 0 && width > 0 && gg_thumbs_due (&self->probe_clock,
            GST_ELEMENT (self), self->is_first, GST_BUFFER_PTS (inbuf), gen, width)) {
      probe.on = TRUE;
      probe.probe = TRUE;
      probe.n = pk >= 0 ? 2 : 1;        /* below it: the node's key */
      probe.cols = 1;
      probe.slots = g_new (gint, 2);
      probe.slots[0] = ps;
      probe.slots[1] = pk;
      probe.ids = node;
      node = NULL;
      gg_probe_geometry (w, h, width, &probe.cw, &probe.ch);
      probe.aw = probe.cw;
      probe.ah = probe.ch * probe.n;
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
    if (op->out == g->final_slot && (i == g->n_ops - 1 || g->cut_slot >= 0)) {
      dst = out;
      wrote_out = TRUE;
    } else if (op->out == g->cut_slot) {
      *cut = gst_buffer_new_allocate (NULL, (gsize) w * h * 4, NULL);
      gst_buffer_map (*cut, &cut_map, GST_MAP_WRITE);
      dst.d8 = cut_map.data;
      dst.d16 = NULL;
      dst.stride = w * 4;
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
    dst.key = op->kind == GG_OP_KEY || op->kind == GG_OP_KEYMIX;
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
    if (op->kind == GG_OP_MEDIA)
      op_media (n, dst, w, h);
    if (op->kind == GG_OP_FX)
      op_fx (&n->fx[(gint) op->w[0]], t, slot[op->in[0]], dst, w, h);
    if (op->kind == GG_OP_KEY)
      op_key (n, slot[op->in[0]], op->n_in > 1 ?
          (const gfloat *) slot[op->in[1]].d16 : NULL, (gfloat *) dst.d16, w, h,
          rin[0]);
    else if (op->kind == GG_OP_KEYMIX)
      op_keymix (op, slot, (gfloat *) dst.d16, (gsize) w * h);
    for (gint y = 0; y < h && op->kind < GG_OP_KEY; y++) {
      const gfloat *key = op->key >= 0 ?
          (const gfloat *) slot[op->key].d16 + (gsize) y * w : NULL;
      const gint n_rows = op->kind == GG_OP_CORRECTOR ? 1 : op->n_in;
      for (gint k = 0; k < n_rows; k++)
        load_row (slot[op->in[k]], y, w, rin[k]);
      switch (op->kind) {
        case GG_OP_CORRECTOR:
          if (op->n_in > 1)
            md_row (n->md, (const gfloat *) slot[op->in[1]].d16, md_w, md_h,
                ((gfloat) y + 0.5f) / (gfloat) h, rin[0], rin[1], w);
          op_corrector (n, rin[0], rin[op->n_in > 1 ? 1 : 0], key, rout, w,
              ((gfloat) y + 0.5f) / (gfloat) h, (gfloat) w / (gfloat) h);
          break;
        case GG_OP_LUT3D:
          if (n->lut)
            op_lut (n, rin[0], rout, w);
          else
            memcpy (rout, rin[0], sizeof (gfloat) * w * 4);
          break;
        case GG_OP_COMPOSITE:
          op_composite (n, rin[0], rin[1], key, rout, w,
              ((gfloat) y + 0.5f) / (gfloat) h, (gfloat) w / (gfloat) h);
          break;
        default:
          if (op->kind == GG_OP_CHANNELS && op->w[0] == GG_CH_ALPHA) {
            memcpy (rout, rin[0], sizeof (gfloat) * w * 4);
            for (gint x = 0; x < w; x++)
              rout[x * 4 + 3] *= key[x];
          } else
            op_mix (op, n, rin, rout, w);
          break;
      }
      store_row (dst, y, w, rout);
    }
    thumbs_slot (&thumbs, op->out, dst, w, h);
    thumbs_slot (&probe, op->out, dst, w, h);

    for (gint k = 0; k <= op->n_in; k++) {
      gint s = k < op->n_in ? op->in[k] : op->key;
      if (s > 0 && g->last_use[s] == i && slot_buf[s] >= 0) {
        in_use[slot_buf[s]] = FALSE;
        slot_buf[s] = -1;
      }
    }
  }
  if (*cut)
    gst_buffer_unmap (*cut, &cut_map);
  if (!wrote_out) {
    for (gint y = 0; y < h; y++) {
      load_row (slot[g->final_slot], y, w, rout);
      store_row (out, y, w, rout);
    }
  }

  if (thumbs.on) {
    gg_thumb_post (GST_ELEMENT (self), thumbs.ids, thumbs.n, thumbs.cols,
        thumbs.cw, thumbs.ch, GST_BUFFER_PTS (inbuf),
        gst_buffer_new_wrapped (thumbs.atlas,
            (gsize) thumbs.aw * thumbs.ah * 4));
    g_free (thumbs.slots);
    g_free (thumbs.ids);
  }
  if (probe.on) {
    gg_probe_post (GST_ELEMENT (self), probe.ids, probe.cw, probe.ch, probe.n > 1,
        GST_BUFFER_PTS (inbuf),
        gst_buffer_new_wrapped (probe.atlas, (gsize) probe.aw * probe.ah * 4));
    g_free (probe.slots);
    g_free (probe.ids);
  }
  g_free (rows);
  g_free (slot);
  g_free (slot_buf);
  g_free (in_use);
  gg_graph_unref (g);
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
  GstBuffer *had = gcc_buffer_get_cut (inframe->buffer);

  gst_cs_grade_graph_run (self, inframe->buffer, src, out, w, h, FALSE,
      &self->cut);
  if (had && !self->cut) {
    GstMapInfo from, to;
    GstBuffer *none = NULL;
    self->cut = gst_buffer_new_allocate (NULL, (gsize) w * h * 4, NULL);
    if (gst_buffer_map (had, &from, GST_MAP_READ)) {
      gst_buffer_map (self->cut, &to, GST_MAP_WRITE);
      Img s = { from.data, NULL, w * 4 }, d = { to.data, NULL, w * 4 };
      gst_cs_grade_graph_run (self, inframe->buffer, s, d, w, h, TRUE, &none);
      gst_buffer_unmap (self->cut, &to);
      gst_buffer_unmap (had, &from);
    }
  }
  return GST_FLOW_OK;
}

static GstFlowReturn
gst_cs_grade_graph_transform (GstBaseTransform * trans, GstBuffer * inbuf,
    GstBuffer * outbuf)
{
  GstCsGradeGraph *self = GST_CS_GRADE_GRAPH (trans);
  GstFlowReturn r =
      GST_BASE_TRANSFORM_CLASS (gst_cs_grade_graph_parent_class)->transform
      (trans, inbuf, outbuf);
  /* (the frame's buffer could not be written to while it was mapped) */
  gcc_buffer_set_cut (outbuf, self->cut);
  self->cut = NULL;
  return r;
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
gst_cs_grade_graph_set_graph (GstCsGradeGraph * self, const gchar * str,
    const gchar * node)
{
  GgGraph *g, *old;
  gchar *warn = NULL;
  gchar *s, *probe;

  /* node: a new probe node with the present graph; else a new graph */
  g_mutex_lock (&self->lock);
  if (node ? g_strcmp0 (node, self->probe_node) == 0
      : g_strcmp0 (str, self->graph_str) == 0) {
    g_mutex_unlock (&self->lock);
    return;
  }
  if (node) {
    g_free (self->probe_node);
    self->probe_node = g_strdup (node);
    self->probe_gen++;
  }
  s = g_strdup (node ? self->graph_str : str);
  probe = g_strdup (self->probe_node);
  g_mutex_unlock (&self->lock);

  g = gg_graph_new (s, probe);
  if (!g->valid)
    warn = g_strdup_printf ("invalid grade graph (%s): the grade passes the "
        "picture through", g->error);
  else if (g->warnings->len)
    warn = g_strdup ((const gchar *) g_ptr_array_index (g->warnings, 0));

  g_mutex_lock (&self->lock);
  g_free (self->graph_str);
  self->graph_str = s;
  old = self->graph;
  self->graph = g;
  if (!node)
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
  g_free (probe);
  gg_graph_unref (old);
}

static void
gst_cs_grade_graph_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstCsGradeGraph *self = GST_CS_GRADE_GRAPH (object);

  switch (prop_id) {
    case PROP_GRAPH:
      gst_cs_grade_graph_set_graph (self, g_value_get_string (value), NULL);
      break;
    case PROP_NODE_THUMBS:
      g_mutex_lock (&self->lock);
      self->node_thumbs = g_value_get_boolean (value);
      self->graph_gen++;
      g_mutex_unlock (&self->lock);
      break;
    case PROP_PROBE_NODE:
      gst_cs_grade_graph_set_graph (self, NULL, g_value_get_string (value) ?
          g_value_get_string (value) : "");
      break;
    case PROP_PROBE_WIDTH:
      g_mutex_lock (&self->lock);
      self->probe_width = g_value_get_int (value);
      self->probe_gen++;
      g_mutex_unlock (&self->lock);
      break;
    case PROP_BYPASS_EMPTY:
      g_mutex_lock (&self->lock);
      self->bypass_empty = g_value_get_boolean (value);
      g_mutex_unlock (&self->lock);
      break;
    case PROP_TIME_OFFSET:
      g_mutex_lock (&self->lock);
      self->time_offset = g_value_get_int64 (value);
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
    case PROP_BYPASS_EMPTY:
      g_value_set_boolean (value, self->bypass_empty);
      break;
    case PROP_TIME_OFFSET:
      g_mutex_lock (&self->lock);
      g_value_set_int64 (value, self->time_offset);
      g_mutex_unlock (&self->lock);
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
  gg_obj_cache_clear (&self->obj_cache);
  gg_graph_unref (self->graph);
  g_free (self->graph_str);
  g_free (self->probe_node);
  g_free (self->last_warning);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_cs_grade_graph_parent_class)->finalize (object);
}

/* Runs in the streaming thread before a buffer is taken: the only moment the
 * mode can change (gstbasetransform.c reads it several times per buffer). The
 * reconfigure makes it decide the output buffers anew. */
static void
gst_cs_grade_graph_before_transform (GstBaseTransform * trans, GstBuffer * buf)
{
  GstCsGradeGraph *self = GST_CS_GRADE_GRAPH (trans);
  gboolean pass;

  g_mutex_lock (&self->lock);
  pass = self->bypass_empty && (!self->graph->valid || self->graph->n_nodes == 0);
  g_mutex_unlock (&self->lock);
  if (pass != gst_base_transform_is_passthrough (trans)) {
    gst_base_transform_set_passthrough (trans, pass);
    gst_base_transform_reconfigure_src (trans);
  }
}

/* A seek or another clip: the next picture is the first one (gg_objects_at ()) */
static gboolean
gst_cs_grade_graph_sink_event (GstBaseTransform * trans, GstEvent * event)
{
  if (GST_EVENT_TYPE (event) == GST_EVENT_SEGMENT
      || GST_EVENT_TYPE (event) == GST_EVENT_FLUSH_STOP)
    g_atomic_int_set (&GST_CS_GRADE_GRAPH (trans)->first, TRUE);
  return GST_BASE_TRANSFORM_CLASS (gst_cs_grade_graph_parent_class)->sink_event
      (trans, event);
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
  GST_BASE_TRANSFORM_CLASS (klass)->sink_event = gst_cs_grade_graph_sink_event;

  g_object_class_install_property (gobject_class, PROP_GRAPH,
      g_param_spec_string ("graph", "Graph",
          "The grade's node graph as JSON: {\"nodes\":[...],\"links\":[...]} "
          "(see gstgradegraphcommon.h). Empty = passthrough.", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_BYPASS_EMPTY,
      g_param_spec_boolean ("bypass-empty", "Bypass when empty",
          "Hand the buffers through untouched while the graph has no nodes "
          "(the grade of the whole timeline: always in the pipeline, seldom "
          "used)", FALSE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_TIME_OFFSET,
      g_param_spec_int64 ("time-offset", "Time offset",
          "Added to a frame's stream time (ns) to get the media time the "
          "graph's keyframes are in: the clip's in-point", G_MININT64,
          G_MAXINT64, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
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

  GST_BASE_TRANSFORM_CLASS (klass)->transform =
      GST_DEBUG_FUNCPTR (gst_cs_grade_graph_transform);
  GST_BASE_TRANSFORM_CLASS (klass)->before_transform =
      GST_DEBUG_FUNCPTR (gst_cs_grade_graph_before_transform);
  GST_BASE_TRANSFORM_CLASS (klass)->stop =
      GST_DEBUG_FUNCPTR (gst_cs_grade_graph_stop);
  vf_class->transform_frame =
      GST_DEBUG_FUNCPTR (gst_cs_grade_graph_transform_frame);
}

static void
gst_cs_grade_graph_init (GstCsGradeGraph * self)
{
  g_mutex_init (&self->lock);
  self->graph = gg_graph_new (NULL, NULL);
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
