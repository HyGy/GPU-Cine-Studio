/* GStreamer
 * Copyright (C) 2026 GPU Cine Studio
 *
 * The effects of a corrector node (params.fx): blur, mosaic, sharpen, glow,
 * vignette, grain, crop, flip, rotate. One effect is one op of the graph (GG_OP_FX); its passes
 * are planned here for both elements (gstglgradegraph.c renders them,
 * gstcsgradegraph.c is the twin). Included by gstgradegraphcommon.h.
 *
 * "fx": [{"type": "blur", "enabled": true, "params": {...}}, ...], run from
 * the first to the last on the node's input, before the node's corrections.
 * The node's matte is made from the untouched input and applied at the end.
 * The effects of the Effects tab are the same: a graph of one node with one
 * effect (ClipEffects::flatten ()).
 *
 * Every length is a fraction of the picture's height H, so a scaled preview,
 * a proxy and the export show the same. Values 0..100 unless noted:
 *   blur      strength 10: sigma = 0.08 H * s^2;  direction 0 (-100 only
 *             vertical .. 100 only horizontal)
 *   mosaic    size 20: square cells of 0.25 H * s, a cell edge in the middle
 *   sharpen   amount 30, radius 20: x + 3 a * (luma - its blur), sigma =
 *             (0.0003 + 0.004 r) H;  threshold 0: smaller differences stay
 *   glow      amount 50, threshold 70, radius 40: what is brighter than the
 *             threshold, blurred (sigma = 0.1 H * r^2), screened over x
 *   vignette  amount 50 (-100 white .. 100 black), size 70, softness 60
 *   grain     amount 25, size 20, colour 0; another pattern for every
 *             picture, made from its media time
 *   crop      left, right, top, bottom 0: % of the picture's width / height
 *             that become transparent; softness 0: inwards, 0.25 H * s
 *   flip      horizontal true, vertical false
 *   rotate    angle 0 (-180..180 degrees, clockwise); fill false: true makes
 *             the picture as much bigger as it takes to have no empty corner
 *
 * A blur wider than a few pixels is made on a picture halved as often as it
 * allows, so a wide one costs less than a narrow one. Blur and mosaic work on
 * premultiplied colours and change the alpha too (a title stays clean).
 */
#ifndef __GST_GRADE_FX_COMMON_H__
#define __GST_GRADE_FX_COMMON_H__

typedef enum
{
  GG_FX_BLUR, GG_FX_MOSAIC, GG_FX_SHARPEN, GG_FX_GLOW, GG_FX_VIGNETTE,
  GG_FX_GRAIN, GG_FX_CROP, GG_FX_FLIP, GG_FX_ROTATE, GG_FX_N
} GgFxType;

#define GG_FX_VALUES 5
#define GG_FX_MAX 32            /* per node */

typedef struct
{
  GgFxType type;
  gfloat v[GG_FX_VALUES];
} GgFx;

static const struct
{
  const gchar *type;
  struct
  {
    const gchar *name;
    gfloat def, min, max;
  } v[GG_FX_VALUES];
} gg_fx_info[GG_FX_N] = {
  {"blur", {{"strength", 10, 0, 100}, {"direction", 0, -100, 100}}},
  {"mosaic", {{"size", 20, 0, 100}}},
  {"sharpen", {{"amount", 30, 0, 100}, {"radius", 20, 0, 100},
          {"threshold", 0, 0, 100}}},
  {"glow", {{"amount", 50, 0, 100}, {"threshold", 70, 0, 100},
          {"radius", 40, 0, 100}}},
  {"vignette", {{"amount", 50, -100, 100}, {"size", 70, 0, 100},
          {"softness", 60, 0, 100}}},
  {"grain", {{"amount", 25, 0, 100}, {"size", 20, 0, 100},
          {"colour", 0, 0, 100}}},
  {"crop", {{"left", 0, 0, 100}, {"right", 0, 0, 100}, {"top", 0, 0, 100},
          {"bottom", 0, 0, 100}, {"softness", 0, 0, 100}}},
  {"flip", {{"horizontal", 1, 0, 1}, {"vertical", 0, 0, 1}}},
  {"rotate", {{"angle", 0, -180, 180}, {"fill", 0, 0, 1}}},
};

G_GNUC_UNUSED static gboolean
gg_fx_works (const GgFx * f)
{
  switch (f->type) {
    case GG_FX_CROP:
      return f->v[0] > 0.0f || f->v[1] > 0.0f || f->v[2] > 0.0f
          || f->v[3] > 0.0f;
    case GG_FX_FLIP:
      return f->v[0] >= 0.5f || f->v[1] >= 0.5f;
    default:                   /* the first value is the strength */
      return f->v[0] != 0.0f;
  }
}

/* The effects that do something, in order; returns their number. */
G_GNUC_UNUSED static gint
gg_fx_parse (const GjVal * list, const gchar * node, GPtrArray * warnings,
    GgFx ** out)
{
  gint n = 0;
  *out = NULL;
  if (!list || list->k != GJ_ARR || list->n == 0)
    return 0;
  *out = g_new0 (GgFx, MIN (list->n, GG_FX_MAX));
  for (guint i = 0; i < list->n && n < GG_FX_MAX; i++) {
    const GjVal *type = gj_get (list->items[i], "type");
    const GjVal *en = gj_get (list->items[i], "enabled");
    const GjVal *params = gj_get (list->items[i], "params");
    GgFx *f = &(*out)[n];
    gint t = 0;
    while (t < GG_FX_N && !(type && type->k == GJ_STR
            && strcmp (type->str, gg_fx_info[t].type) == 0))
      t++;
    if (t == GG_FX_N) {
      g_ptr_array_add (warnings, g_strdup_printf ("node %s: unknown effect "
              "'%s'", node, type && type->k == GJ_STR ? type->str : ""));
      continue;
    }
    if (en && en->k == GJ_FALSE)
      continue;
    f->type = (GgFxType) t;
    memset (f->v, 0, sizeof (f->v));
    for (gint k = 0; k < GG_FX_VALUES && gg_fx_info[t].v[k].name; k++) {
      const GjVal *b = gj_get (params, gg_fx_info[t].v[k].name);
      const gdouble d = b && b->k == GJ_TRUE ? 1.0 : b && b->k == GJ_FALSE ?
          0.0 : gg_num (params, gg_fx_info[t].v[k].name, gg_fx_info[t].v[k].def);
      f->v[k] = (gfloat) CLAMP (d, gg_fx_info[t].v[k].min,
          gg_fx_info[t].v[k].max);
    }
    if (gg_fx_works (f))
      n++;
  }
  return n;
}

/* Flip and Rotate: where the picture shows its input. m: a point's offset from
 * the middle, in fractions of the picture's size, -> that in the input (row by
 * row); FALSE: the effect does not move the picture. */
G_GNUC_UNUSED static gboolean
gg_fx_turn (const GgFx * f, gint w, gint h, gfloat m[4])
{
  m[1] = m[2] = 0.0f;
  if (f->type == GG_FX_FLIP) {
    m[0] = f->v[0] >= 0.5f ? -1.0f : 1.0f;
    m[3] = f->v[1] >= 0.5f ? -1.0f : 1.0f;
    return TRUE;
  }
  if (f->type == GG_FX_ROTATE) {
    const gdouble a = f->v[0] * G_PI / 180.0, wh = (gdouble) w / h;
    const gboolean right = fmod (fabs (f->v[0]), 90.0) == 0.0;
    const gdouble c = right ? floor (cos (a) + 0.5) : cos (a);
    const gdouble s = right ? floor (sin (a) + 0.5) : sin (a);
    const gdouble z = f->v[1] >= 0.5f ? fabs (c) + fabs (s) * MAX (wh, 1.0 / wh)
        : 1.0;
    m[0] = m[3] = (gfloat) (c / z);
    m[1] = (gfloat) (s / z / wh);
    m[2] = (gfloat) (-s / z * wh);
    return TRUE;
  }
  return FALSE;
}

/* --- the plan --- */

#define GG_FX_TAPS 10           /* on each side */
#define GG_FX_MAX_PASSES 24
#define GG_FX_SRC (-1)          /* the op's input */
#define GG_NOISE_N 256          /* the grain's table is this wide and high */

typedef enum
{
  GG_FP_COPY,                   /* bilinear, to another size */
  GG_FP_GAUSS,                  /* dx, dy: one texel of `in`, along or down
                                 * (all others: both) */
  GG_FP_BRIGHT,                 /* p0 threshold */
  GG_FP_MOSAIC,                 /* p0, p1: a cell in texture coordinates */
  GG_FP_SHARPEN,                /* in2: the blur; p0 gain, p1 threshold */
  GG_FP_GLOW,                   /* in2: the blur; p0 gain */
  GG_FP_VIGNETTE,               /* p0 amount, p1 start, p2 width */
  GG_FP_GRAIN,                  /* p0 strength, p1 colour, p2, p3 cells across
                                 * and down, p4, p5 the table's offset */
  GG_FP_CROP,                   /* p0..3 the edges: left, top, right, bottom,
                                 * p4, p5 the width of the fall-off (1 / it) */
  GG_FP_PICTURE = 10,           /* a Media node: p0, p1 a frame's fractions ->
                                 * the picture's, p2, p3 its middle, p4, p5 its
                                 * size in pixels of the frame, p6 opacity */
  GG_FP_PLACE = 9               /* p0..3 gg_fx_turn (), p4, p5 the input's
                                 * size in pixels of the result */
} GgFxPassKind;

typedef struct
{
  GgFxPassKind kind;
  gint in, in2;                 /* pass index or GG_FX_SRC */
  gint w, h;                    /* the size it writes */
  gfloat dx, dy;
  gfloat prem, unprem;          /* 1: multiply by / divide by alpha */
  gfloat p[8];
  gfloat g[GG_FX_TAPS + 1];
} GgFxPass;

typedef struct
{
  GgFxPass *p;
  gint n;
  gint w, h;
} GgFxPlan;

G_GNUC_UNUSED static GgFxPass *
gg_fp_add (GgFxPlan * pl, GgFxPassKind kind, gint in, gint w, gint h)
{
  GgFxPass *p;
  g_assert (pl->n < GG_FX_MAX_PASSES);
  p = &pl->p[pl->n++];
  memset (p, 0, sizeof (*p));
  p->kind = kind;
  p->in = p->in2 = in;
  p->w = w;
  p->h = h;
  p->dx = 1.0f / (gfloat) (in == GG_FX_SRC ? pl->w : pl->p[in].w);
  p->dy = 1.0f / (gfloat) (in == GG_FX_SRC ? pl->h : pl->p[in].h);
  return p;
}

G_GNUC_UNUSED static void
gg_fp_size (const GgFxPlan * pl, gint in, gint * w, gint * h)
{
  *w = in == GG_FX_SRC ? pl->w : pl->p[in].w;
  *h = in == GG_FX_SRC ? pl->h : pl->p[in].h;
}

/* Halves the picture until a texel is `texel_x` (`texel_y`) pixels of the
 * full size or the next step would be wider. */
G_GNUC_UNUSED static gint
gg_fp_halve (GgFxPlan * pl, gint in, gdouble texel_x, gdouble texel_y,
    gboolean prem)
{
  for (;;) {
    gint w, h;
    gg_fp_size (pl, in, &w, &h);
    const gboolean x = w > 8 && 2.0 * pl->w / w <= texel_x;
    const gboolean y = h > 8 && 2.0 * pl->h / h <= texel_y;
    if (!x && !y)
      return in;
    GgFxPass *p = gg_fp_add (pl, GG_FP_COPY, in, x ? (w + 1) / 2 : w,
        y ? (h + 1) / 2 : h);
    p->prem = prem && in == GG_FX_SRC;
    in = pl->n - 1;
  }
}

G_GNUC_UNUSED static gint
gg_fp_gauss (GgFxPlan * pl, gint in, gdouble sigma, gboolean vert,
    gboolean prem)
{
  gint w, h;
  gdouble v[GG_FX_TAPS + 1], sum = 0;
  gg_fp_size (pl, in, &w, &h);
  /* what the halving and the bilinear reading back have blurred already */
  const gdouble f = vert ? (gdouble) pl->h / h : (gdouble) pl->w / w;
  const gdouble had = f > 1.01 ? (f * f - 1.0) / 12.0 + f * f / 6.0 : 0.0;
  const gdouble s = sqrt (MAX (0.0, sigma * sigma - had)) / f;
  if (s < 0.15)
    return in;
  GgFxPass *p = gg_fp_add (pl, GG_FP_GAUSS, in, w, h);
  for (gint k = 0; k <= GG_FX_TAPS; k++) {
    v[k] = exp (-0.5 * k * k / (s * s));
    sum += k ? 2 * v[k] : v[k];
  }
  for (gint k = 0; k <= GG_FX_TAPS; k++)
    p->g[k] = (gfloat) (v[k] / sum);
  p->dx = vert ? 0.0f : 1.0f / (gfloat) w;
  p->dy = vert ? 1.0f / (gfloat) h : 0.0f;
  p->prem = prem && in == GG_FX_SRC;
  return pl->n - 1;
}

/* A blur of sigma sx, sy (pixels of the full size); its size may be smaller */
G_GNUC_UNUSED static gint
gg_fp_blur (GgFxPlan * pl, gint in, gdouble sx, gdouble sy, gboolean prem)
{
  /* 10 taps on each side carry a sigma of 3.2 texels */
  in = gg_fp_halve (pl, in, sx > 3.2 ? 2.0 * sx / 3.2 : 1.0,
      sy > 3.2 ? 2.0 * sy / 3.2 : 1.0, prem);
  in = gg_fp_gauss (pl, in, sx, FALSE, prem);
  return gg_fp_gauss (pl, in, sy, TRUE, prem);
}

/* The passes of one effect for a w x h picture at media time t into
 * out[GG_FX_MAX_PASSES]; the last one writes the result in full size. */
G_GNUC_UNUSED static gint
gg_fx_passes (const GgFx * f, gint w, gint h, gdouble t, GgFxPass * out)
{
  GgFxPlan pl = { out, 0, w, h };
  const gdouble a = f->v[0] / 100.0, b = f->v[1] / 100.0, c = f->v[2] / 100.0;
  GgFxPass *p;

  switch (f->type) {
    case GG_FX_BLUR:{
      const gdouble s = 0.08 * h * a * a;
      const gint in = gg_fp_blur (&pl, GG_FX_SRC, s * MIN (1.0, 1.0 + b),
          s * MIN (1.0, 1.0 - b), TRUE);
      /* the result as a copy: full size, not premultiplied */
      p = gg_fp_add (&pl, GG_FP_COPY, in, w, h);
      p->unprem = in == GG_FX_SRC ? 0.0f : 1.0f;
      break;
    }
    case GG_FX_MOSAIC:{
      const gdouble cell = MAX (1.0, 0.25 * h * a);
      const gint in = gg_fp_halve (&pl, GG_FX_SRC, cell / 4.0, cell / 4.0,
          TRUE);
      p = gg_fp_add (&pl, GG_FP_MOSAIC, in, w, h);
      p->prem = in == GG_FX_SRC;
      p->unprem = 1.0f;
      p->p[0] = (gfloat) (cell / w);
      p->p[1] = (gfloat) (cell / h);
      break;
    }
    case GG_FX_SHARPEN:{
      const gdouble s = (0.0003 + 0.004 * b) * h;
      const gint in = gg_fp_blur (&pl, GG_FX_SRC, s, s, FALSE);
      p = gg_fp_add (&pl, GG_FP_SHARPEN, GG_FX_SRC, w, h);
      p->in2 = in;
      p->p[0] = (gfloat) (3.0 * a);
      p->p[1] = (gfloat) (0.1 * c);
      break;
    }
    case GG_FX_GLOW:{
      const gdouble s = MAX (0.002, 0.1 * c * c) * h;
      gint in;
      p = gg_fp_add (&pl, GG_FP_BRIGHT, GG_FX_SRC, MAX (1, (w + 1) / 2),
          MAX (1, (h + 1) / 2));
      p->p[0] = (gfloat) b;
      in = gg_fp_blur (&pl, 0, s, s, FALSE);
      p = gg_fp_add (&pl, GG_FP_GLOW, GG_FX_SRC, w, h);
      p->in2 = in;
      p->p[0] = (gfloat) (2.0 * a);
      break;
    }
    case GG_FX_VIGNETTE:{
      const gdouble soft = MAX (0.01, c);
      p = gg_fp_add (&pl, GG_FP_VIGNETTE, GG_FX_SRC, w, h);
      p->p[0] = (gfloat) a;
      p->p[1] = (gfloat) (b - soft / 2.0);
      p->p[2] = (gfloat) soft;
      break;
    }
    case GG_FX_CROP:{
      /* one pixel wide at least; an edge at the picture's own edge has none */
      const gdouble s = MAX (1.0, 0.25 * h * f->v[4] / 100.0);
      p = gg_fp_add (&pl, GG_FP_CROP, GG_FX_SRC, w, h);
      for (gint k = 0; k < 4; k++) {
        const gint size = k & 1 ? h : w;
        const gdouble in = f->v[k == 0 ? 0 : k == 1 ? 2 : k == 2 ? 1 : 3] / 100.0
            * size;
        const gdouble at = (in >= s ? in : 2.0 * in - s) - (s <= 1.0 ? 0.5 : 0.0);
        p->p[k] = (gfloat) (at / size);
      }
      p->p[4] = (gfloat) (w / s);
      p->p[5] = (gfloat) (h / s);
      break;
    }
    case GG_FX_FLIP:
    case GG_FX_ROTATE:{
      gfloat m[4];
      gg_fx_turn (f, w, h, m);
      p = gg_fp_add (&pl, GG_FP_PLACE, GG_FX_SRC, w, h);
      p->prem = p->unprem = 1.0f;
      memcpy (p->p, m, sizeof (m));
      {                         /* 1 / how much of the input a pixel steps */
        const gdouble a = f->type == GG_FX_ROTATE && f->v[1] >= 0.5f ?
            1.0 / sqrt (fabs ((gdouble) m[0] * m[3] - (gdouble) m[1] * m[2]))
            : 1.0;
        p->p[4] = (gfloat) (w * a);
        p->p[5] = (gfloat) (h * a);
      }
      break;
    }
    default:{                  /* GG_FX_GRAIN */
      const gdouble cell = (0.0006 + 0.004 * b) * h;
      guint64 z = (guint64) (gint64) floor (t * 1000.0 + 0.5)
          + G_GUINT64_CONSTANT (0x9E3779B97F4A7C15);
      z = (z ^ (z >> 30)) * G_GUINT64_CONSTANT (0xBF58476D1CE4E5B9);
      z = (z ^ (z >> 27)) * G_GUINT64_CONSTANT (0x94D049BB133111EB);
      z ^= z >> 31;
      p = gg_fp_add (&pl, GG_FP_GRAIN, GG_FX_SRC, w, h);
      /* grains finer than a pixel of a scaled picture are averaged by it */
      p->p[0] = (gfloat) (0.6 * a * a * MIN (1.0, cell));
      p->p[1] = (gfloat) c;
      p->p[2] = (gfloat) (w / cell);
      p->p[3] = (gfloat) (h / cell);
      p->p[4] = (gfloat) (z & (GG_NOISE_N - 1));
      p->p[5] = (gfloat) ((z >> 16) & (GG_NOISE_N - 1));
      break;
    }
  }
  return pl.n;
}

G_GNUC_UNUSED static void
gg_fx_last_use (const GgFxPass * p, gint n, gint * last)
{
  for (gint i = 0; i < n; i++) {
    last[i] = i;
    if (p[i].in >= 0)
      last[p[i].in] = i;
    if (p[i].in2 >= 0)
      last[p[i].in2] = i;
  }
}

/* The grain's table: GG_NOISE_N^2 RGBA texels, each channel normally
 * distributed around 127.5 with a sigma of 255 / 6. The same everywhere. */
G_GNUC_UNUSED static const guint8 *
gg_fx_noise (void)
{
  static gsize once = 0;
  static guint8 *table = NULL;
  if (g_once_init_enter (&once)) {
    guint64 s = G_GUINT64_CONSTANT (0x2545F4914F6CDD1D);
    guint8 *d = g_new (guint8, GG_NOISE_N * GG_NOISE_N * 4);
    for (gint i = 0; i < GG_NOISE_N * GG_NOISE_N * 4; i++) {
      gdouble v = 0;            /* the sum of 12 uniform numbers: sigma 1 */
      for (gint k = 0; k < 12; k++) {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        v += (gdouble) (s >> 40) / (gdouble) (1 << 24);
      }
      v = 127.5 + (v - 6.0) * 255.0 / 6.0;
      d[i] = (guint8) CLAMP (v + 0.5, 0.0, 255.0);
    }
    table = d;
    g_once_init_leave (&once, 1);
  }
  return table;
}

/* --- the maths of the last passes, C side; the GLSL twins are in
 * gstglgradegraph.c (fx_frag_body) --- */

G_GNUC_UNUSED static inline gfloat
gg_fx_smooth (gfloat x)
{
  x = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
  return x * x * (3.0f - 2.0f * x);
}

/* x: the input, b: the in2 picture, both at the pixel's place (u, v) */
G_GNUC_UNUSED static inline void
gg_fx_pixel (const GgFxPass * p, const gfloat * x, const gfloat * b, gfloat u,
    gfloat v, gfloat * y)
{
  y[3] = x[3];
  switch (p->kind) {
    case GG_FP_BRIGHT:{
      const gfloat m = MAX (MAX (x[0], x[1]), x[2]);
      const gfloat k = gg_fx_smooth ((m - p->p[0]) / 0.2f + 0.5f) * x[3];
      for (gint c = 0; c < 3; c++)
        y[c] = x[c] * k;
      break;
    }
    case GG_FP_SHARPEN:{
      gfloat d = 0.2126f * (x[0] - b[0]) + 0.7152f * (x[1] - b[1])
          + 0.0722f * (x[2] - b[2]);
      d = d > 0.0f ? MAX (d - p->p[1], 0.0f) : MIN (d + p->p[1], 0.0f);
      for (gint c = 0; c < 3; c++)
        y[c] = x[c] + p->p[0] * d;
      break;
    }
    case GG_FP_GLOW:
      for (gint c = 0; c < 3; c++)
        y[c] = 1.0f - (1.0f - x[c]) * (1.0f - MIN (b[c] * p->p[0], 1.0f));
      break;
    case GG_FP_VIGNETTE:{
      const gfloat dx = 2.0f * u - 1.0f, dy = 2.0f * v - 1.0f;
      const gfloat r = sqrtf ((dx * dx + dy * dy) * 0.5f);
      const gfloat k = gg_fx_smooth ((r - p->p[1]) / p->p[2]) * p->p[0];
      for (gint c = 0; c < 3; c++)
        y[c] = k > 0.0f ? x[c] * (1.0f - k) : x[c] - (1.0f - x[c]) * k;
      break;
    }
    case GG_FP_GRAIN:{
      const guint8 *t = gg_fx_noise ();
      const gfloat gx = u * p->p[2], gy = v * p->p[3];
      const gfloat fx = gx - floorf (gx), fy = gy - floorf (gy);
      const gint ix = (gint) (floorf (gx) + p->p[4]);
      const gint iy = (gint) (floorf (gy) + p->p[5]);
      gfloat n[4];
      const gfloat l = gg_kclamp (0.2126f * x[0] + 0.7152f * x[1]
          + 0.0722f * x[2]);
      const gfloat k = p->p[0] * (0.3f + 2.8f * l * (1.0f - l));
#define GG_NT(i, j, c) (t[(((iy + (j)) & (GG_NOISE_N - 1)) * GG_NOISE_N \
          + ((ix + (i)) & (GG_NOISE_N - 1))) * 4 + (c)] / 255.0f)
      for (gint c = 0; c < 4; c++) {
        const gfloat a0 = GG_NT (0, 0, c), a1 = GG_NT (0, 1, c);
        const gfloat top = a0 + (GG_NT (1, 0, c) - a0) * fx;
        const gfloat low = a1 + (GG_NT (1, 1, c) - a1) * fx;
        n[c] = top + (low - top) * fy - 0.5f;
      }
#undef GG_NT
      for (gint c = 0; c < 3; c++)
        y[c] = x[c] + k * (n[3] + (n[c] - n[3]) * p->p[1]);
      break;
    }
    case GG_FP_CROP:
      for (gint c = 0; c < 3; c++)
        y[c] = x[c];
      y[3] = x[3] * gg_fx_smooth ((u - p->p[0]) * p->p[4])
          * gg_fx_smooth ((v - p->p[1]) * p->p[5])
          * gg_fx_smooth ((1.0f - u - p->p[2]) * p->p[4])
          * gg_fx_smooth ((1.0f - v - p->p[3]) * p->p[5]);
      break;
    default:
      for (gint c = 0; c < 3; c++)
        y[c] = x[c];
      break;
  }
}

/* GG_FP_PICTURE: where (u, v) is in the picture; how much of it is seen */
G_GNUC_UNUSED static inline gfloat
gg_fx_picture (const GgFxPass * p, gfloat u, gfloat v, gfloat * iu,
    gfloat * iv)
{
  *iu = (u - p->p[2]) * p->p[0] + 0.5f;
  *iv = (v - p->p[3]) * p->p[1] + 0.5f;
  return gg_kclamp (MIN (*iu, 1.0f - *iu) * p->p[4] + 0.5f)
      * gg_kclamp (MIN (*iv, 1.0f - *iv) * p->p[5] + 0.5f) * p->p[6];
}

/* GG_FP_PLACE: where (u, v) is in the input; how much of the pixel is on it */
G_GNUC_UNUSED static inline gfloat
gg_fx_place (const GgFxPass * p, gfloat u, gfloat v, gfloat * iu, gfloat * iv)
{
  const gfloat x = u - 0.5f, y = v - 0.5f;
  *iu = p->p[0] * x + p->p[1] * y + 0.5f;
  *iv = p->p[2] * x + p->p[3] * y + 0.5f;
  return gg_kclamp (MIN (*iu, 1.0f - *iu) * p->p[4] + 0.5f)
      * gg_kclamp (MIN (*iv, 1.0f - *iv) * p->p[5] + 0.5f);
}

#endif
