/* GStreamer
 * Copyright (C) 2026 GPU Cine Studio
 *
 * The key of a corrector node with Matte Finesse, Key palette values or a key
 * input: a list of full-size passes over single-channel images, planned here
 * for both elements (gstglgradegraph.c renders them, gstcsgradegraph.c is the
 * twin). Included by gstgradegraphcommon.h, after GgMatte.
 *
 * A node without any of these keeps the matte inside its corrector pass.
 *
 * "finesse" (the qualifier's only, 0..100 unless noted; every length is a
 * fraction of the picture height, so a scaled preview = the export):
 *   preFilter    gaussian of the picture the qualifier reads, sigma 0.4 % H
 *   (qualifier, black / white clip, invert)
 *   denoise      1..4 medians of 3x3 taps
 *   cleanBlack / cleanWhite   what is alone in a black (white) area goes: the
 *                neighbourhood's average b (gaussian, 0.6 % H) under t =
 *                value / 200 pulls to black, 0 at t / 2 and lower
 *   morph, radius, iterations   shrink | grow | open | close by an octagon of
 *                radius x iterations, 100 = 2 % H each
 *   blurRadius   gaussian, 100 = sigma 4 % H
 *   inOutRatio   -100..100: moves the soft edge inwards / outwards
 *   shadow, midtone, highlight   the key's strength by the picture's luma
 *   postFilter   the key's edge follows the picture's edges (joint bilateral)
 * "key" (Key palette):
 *   qualGain qualOffset; qualMask: qualifier + windows instead of x
 *   inGain inOffset inInvert, inBlurR (0..100 as blurRadius), inBlurHV
 *   (-100 vertical only .. 100 horizontal only); inMask: the key input is
 *   added to the node's own key instead of limiting it
 *   outGain outOffset: the finished key; also the node's strength
 */
#ifndef __GST_GRADE_KEY_COMMON_H__
#define __GST_GRADE_KEY_COMMON_H__

typedef enum
{ GG_MORPH_SHRINK, GG_MORPH_GROW, GG_MORPH_OPEN, GG_MORPH_CLOSE } GgMorph;

typedef struct
{
  gfloat pre, denoise, clean_black, clean_white, blur, ratio, post;
  gfloat tone[3];
  GgMorph morph;
  gfloat radius;                /* x iterations */
  gboolean finesse;             /* any of the above does something */

  gfloat q_gain, q_off;
  gboolean q_mask;
  gfloat in_gain, in_off, in_blur, in_hv;
  gboolean in_inv, in_mask;
  gfloat out_gain, out_off;
  gboolean own;                 /* q_ or out_ values do something */
} GgKey;

#define GG_BLUR_TAPS 6          /* on each side */
#define GG_KEY_MAX_PASSES 128
/* pass inputs that are not another pass */
#define GG_KIN_IMAGE (-1)       /* the node's input picture */
#define GG_KIN_KEY (-2)         /* the key input */
#define GG_KIN_NONE (-3)

typedef enum
{
  GG_KP_BLUR,                   /* rgb, one direction, steps (dx, dy) */
  GG_KP_QUAL,                   /* in: picture */
  GG_KP_MEDIAN,                 /* dx: tap distance; p0 amount */
  GG_KP_CLEAN,                  /* in2: average; p0 black, p1 white */
  GG_KP_EXTREME,                /* p0 > 0: max, else min of 3 taps */
  GG_KP_RATIO,                  /* p0: -1..1 */
  GG_KP_TONE,                   /* in2: picture; p0..p2 */
  GG_KP_EDGE,                   /* in2: picture; p0 amount */
  GG_KP_FINAL                   /* in: qualifier's key, in2: key input */
} GgKeyPassKind;

typedef struct
{
  GgKeyPassKind kind;
  gint in, in2;                 /* pass index or GG_KIN_* */
  gint dx, dy;                  /* whole pixels */
  gfloat p[4];
  gfloat w[GG_BLUR_TAPS + 1];
} GgKeyPass;

G_GNUC_UNUSED static void
gg_key_parse (GgKey * k, const GjVal * params)
{
  const GjVal *f = gj_get (gj_get (params, "qualifier"), "finesse");
  const GjVal *o = gj_get (params, "key");
  const GjVal *mv = gj_get (f, "morph");
  const gchar *ms = mv && mv->k == GJ_STR ? mv->str : "shrink";
#define PCT(name, def) ((gfloat) (CLAMP (gg_num (f, name, def), 0.0, 100.0) / 100.0))
  k->pre = PCT ("preFilter", 0);
  k->denoise = PCT ("denoise", 0);
  k->clean_black = PCT ("cleanBlack", 0);
  k->clean_white = PCT ("cleanWhite", 0);
  k->blur = PCT ("blurRadius", 0);
  k->post = PCT ("postFilter", 0);
  k->tone[0] = PCT ("shadow", 100);
  k->tone[1] = PCT ("midtone", 100);
  k->tone[2] = PCT ("highlight", 100);
  k->radius = PCT ("radius", 0)
      * (gfloat) floor (CLAMP (gg_num (f, "iterations", 1), 1.0, 10.0));
#undef PCT
  k->ratio = (gfloat) (CLAMP (gg_num (f, "inOutRatio", 0), -100.0, 100.0)
      / 100.0);
  k->morph = strcmp (ms, "grow") == 0 ? GG_MORPH_GROW
      : strcmp (ms, "open") == 0 ? GG_MORPH_OPEN
      : strcmp (ms, "close") == 0 ? GG_MORPH_CLOSE : GG_MORPH_SHRINK;
  k->finesse = k->pre > 0 || k->denoise > 0 || k->clean_black > 0
      || k->clean_white > 0 || k->blur > 0 || k->post > 0 || k->ratio != 0
      || k->radius > 0 || k->tone[0] < 1 || k->tone[1] < 1 || k->tone[2] < 1;

  k->q_gain = (gfloat) gg_num (o, "qualGain", 1);
  k->q_off = (gfloat) gg_num (o, "qualOffset", 0);
  k->q_mask = gg_bool (o, "qualMask");
  k->in_gain = (gfloat) gg_num (o, "inGain", 1);
  k->in_off = (gfloat) gg_num (o, "inOffset", 0);
  k->in_blur = (gfloat) (CLAMP (gg_num (o, "inBlurR", 0), 0.0, 100.0) / 100.0);
  k->in_hv = (gfloat) (CLAMP (gg_num (o, "inBlurHV", 0), -100.0, 100.0)
      / 100.0);
  k->in_inv = gg_bool (o, "inInvert");
  k->in_mask = gg_bool (o, "inMask");
  k->out_gain = (gfloat) gg_num (o, "outGain", 1);
  k->out_off = (gfloat) gg_num (o, "outOffset", 0);
  k->own = k->q_gain != 1 || k->q_off != 0 || k->q_mask || k->out_gain != 1
      || k->out_off != 0;
}

/* --- the plan --- */

typedef struct
{
  GgKeyPass *p;
  gint n;
  gint w, h;
} GgKeyPlan;

G_GNUC_UNUSED static GgKeyPass *
gg_kp_add (GgKeyPlan * pl, GgKeyPassKind kind, gint in, gint in2)
{
  GgKeyPass *p;
  g_assert (pl->n < GG_KEY_MAX_PASSES);
  p = &pl->p[pl->n++];
  memset (p, 0, sizeof (*p));
  p->kind = kind;
  p->in = in;
  p->in2 = in2;
  return p;
}

/* A gaussian of `sigma` pixels in one direction as 1..4 passes of 13 taps:
 * each one's taps are as far apart as the passes before it allow. */
G_GNUC_UNUSED static gint
gg_kp_blur1 (GgKeyPlan * pl, gint in, gdouble sigma, gboolean vert)
{
  static const gdouble T[4] = { 1, 3, 11, 38 }, S[4] = { 2.4, 7.2, 26, 91 };
  gdouble cap = 0, f;
  gint n = 0;
  if (sigma < 0.3)
    return in;
  while (n < 4 && (n == 0 || cap < sigma)) {
    cap = sqrt (cap * cap + S[n] * S[n]);
    n++;
  }
  f = sigma / cap;
  for (gint i = 0; i < n; i++) {
    GgKeyPass *p = gg_kp_add (pl, GG_KP_BLUR, in, GG_KIN_NONE);
    const gint t = MAX (1, (gint) floor (T[i] * f + 0.5));
    gdouble v[GG_BLUR_TAPS + 1], sum = 0;
    for (gint k = 0; k <= GG_BLUR_TAPS; k++) {
      const gdouble x = k * t / (S[i] * f);
      v[k] = exp (-0.5 * x * x);
      sum += k ? 2 * v[k] : v[k];
    }
    for (gint k = 0; k <= GG_BLUR_TAPS; k++)
      p->w[k] = (gfloat) (v[k] / sum);
    p->dx = vert ? 0 : t;
    p->dy = vert ? t : 0;
    in = pl->n - 1;
  }
  return in;
}

G_GNUC_UNUSED static gint
gg_kp_blur (GgKeyPlan * pl, gint in, gdouble sh, gdouble sv)
{
  return gg_kp_blur1 (pl, gg_kp_blur1 (pl, in, sh, FALSE), sv, TRUE);
}

/* min / max over a line of 2 * len + 1 pixels in direction (dx, dy) */
G_GNUC_UNUSED static gint
gg_kp_line (GgKeyPlan * pl, gint in, gint len, gint dx, gint dy, gboolean max)
{
  gint done = 0;
  while (done < len) {
    const gint s = MIN (2 * done + 1, len - done);
    GgKeyPass *p = gg_kp_add (pl, GG_KP_EXTREME, in, GG_KIN_NONE);
    p->dx = dx * s;
    p->dy = dy * s;
    p->p[0] = max ? 1.0f : -1.0f;
    in = pl->n - 1;
    done += s;
  }
  return in;
}

/* min / max over an octagon of radius r: two lines and two diagonals */
G_GNUC_UNUSED static gint
gg_kp_octagon (GgKeyPlan * pl, gint in, gint r, gboolean max)
{
  gint d = MIN ((gint) (r * 0.2929 + 0.5), (r - 1) / 2), a = r - 2 * d;
  in = gg_kp_line (pl, in, a, 1, 0, max);
  in = gg_kp_line (pl, in, a, 0, 1, max);
  in = gg_kp_line (pl, in, d, 1, 1, max);
  return gg_kp_line (pl, in, d, 1, -1, max);
}

/* The passes of one node's key into out[GG_KEY_MAX_PASSES]; the last one is
 * the key. Returns their number (>= 1). */
G_GNUC_UNUSED static gint
gg_key_passes (const GgMatte * m, const GgKey * k, gboolean has_kin, gint w,
    gint h, GgKeyPass * out)
{
  GgKeyPlan pl = { out, 0, w, h };
  gint q = GG_KIN_NONE, kin = GG_KIN_NONE;
  GgKeyPass *p;

  if (m->qual > 0) {
    q = gg_kp_blur (&pl, GG_KIN_IMAGE, k->pre * 0.004 * h, k->pre * 0.004 * h);
    gg_kp_add (&pl, GG_KP_QUAL, q, GG_KIN_NONE);
    q = pl.n - 1;
    if (k->denoise > 0) {
      const gint n = (gint) ceil (k->denoise * 4 - 1e-6);
      const gint unit = MAX (1, (gint) (h / 360.0 + 0.5));
      for (gint i = 0; i < n; i++) {
        p = gg_kp_add (&pl, GG_KP_MEDIAN, q, GG_KIN_NONE);
        p->dx = p->dy = unit * (1 + i / 2);
        p->p[0] = MIN (1.0f, k->denoise * 4 - i);
        q = pl.n - 1;
      }
    }
    if (k->clean_black > 0 || k->clean_white > 0) {
      const gint avg = gg_kp_blur (&pl, q, 0.006 * h, 0.006 * h);
      p = gg_kp_add (&pl, GG_KP_CLEAN, q, avg);
      p->p[0] = k->clean_black * 0.5f;
      p->p[1] = k->clean_white * 0.5f;
      q = pl.n - 1;
    }
    if (k->radius > 0) {
      const gint r = MAX (1, (gint) (k->radius * 0.02 * h + 0.5));
      const gboolean first = k->morph == GG_MORPH_GROW
          || k->morph == GG_MORPH_CLOSE;
      q = gg_kp_octagon (&pl, q, r, first);
      if (k->morph == GG_MORPH_OPEN || k->morph == GG_MORPH_CLOSE)
        q = gg_kp_octagon (&pl, q, r, !first);
    }
    q = gg_kp_blur (&pl, q, k->blur * 0.04 * h, k->blur * 0.04 * h);
    if (k->ratio != 0) {
      p = gg_kp_add (&pl, GG_KP_RATIO, q, GG_KIN_NONE);
      p->p[0] = k->ratio;
      q = pl.n - 1;
    }
    if (k->tone[0] < 1 || k->tone[1] < 1 || k->tone[2] < 1) {
      p = gg_kp_add (&pl, GG_KP_TONE, q, GG_KIN_IMAGE);
      for (gint i = 0; i < 3; i++)
        p->p[i] = k->tone[i];
      q = pl.n - 1;
    }
    if (k->post > 0) {
      const gint unit = MAX (1, (gint) (h / 360.0 + 0.5));
      for (gint i = 0; i < 4; i++) {
        const gint d = i < 2 ? 2 * unit : unit; /* a wide round first */
        p = gg_kp_add (&pl, GG_KP_EDGE, q, GG_KIN_IMAGE);
        p->dx = i % 2 ? 0 : d;
        p->dy = i % 2 ? d : 0;
        p->p[0] = k->post;
        q = pl.n - 1;
      }
    }
  }
  if (has_kin)
    kin = gg_kp_blur (&pl, GG_KIN_KEY,
        k->in_blur * 0.04 * h * MIN (1.0f, 1.0f + k->in_hv),
        k->in_blur * 0.04 * h * MIN (1.0f, 1.0f - k->in_hv));
  gg_kp_add (&pl, GG_KP_FINAL, q, kin);
  return pl.n;
}

/* pass -> the last pass that reads it (its own index: none does) */
G_GNUC_UNUSED static void
gg_key_last_use (const GgKeyPass * p, gint n, gint * last)
{
  for (gint i = 0; i < n; i++) {
    last[i] = i;
    if (p[i].in >= 0)
      last[p[i].in] = i;
    if (p[i].in2 >= 0)
      last[p[i].in2] = i;
  }
}

/* --- the maths, C side; the GLSL twins are in gstglgradegraph.c --- */

G_GNUC_UNUSED static inline gfloat
gg_kclamp (gfloat v)
{
  return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

G_GNUC_UNUSED static inline gfloat
gg_kclean (gfloat k, gfloat b, const gfloat * p)
{
  if (p[0] > 0.0f)
    k = k * gg_kclamp (2.0f * b / p[0] - 1.0f);
  if (p[1] > 0.0f)
    k = 1.0f - (1.0f - k) * gg_kclamp (2.0f * (1.0f - b) / p[1] - 1.0f);
  return k;
}

G_GNUC_UNUSED static inline gfloat
gg_kratio (gfloat k, gfloat r)
{
  if (r > 0.0f)
    return MIN (1.0f, k * (1.0f + r));
  return 1.0f - MIN (1.0f, (1.0f - k) * (1.0f - r));
}

G_GNUC_UNUSED static inline gfloat
gg_ktone (gfloat k, gfloat l, const gfloat * p)
{
  const gfloat s = MAX (0.0f, 1.0f - 2.0f * l), h = MAX (0.0f, 2.0f * l - 1.0f);
  return k * (p[0] * s + p[1] * (1.0f - s - h) + p[2] * h);
}

/* median of nine (Paeth / Smith's 19 exchanges) */
#define GG_MEDIAN9(X) \
  X (1, 2) X (4, 5) X (7, 8) X (0, 1) X (3, 4) X (6, 7) X (1, 2) X (4, 5) \
  X (7, 8) X (0, 3) X (5, 8) X (4, 7) X (3, 6) X (1, 4) X (2, 5) X (4, 7) \
  X (4, 2) X (6, 4) X (4, 2)

G_GNUC_UNUSED static inline gfloat
gg_kmedian (gfloat * v)
{
#define GG_X(a, b) { const gfloat t = MIN (v[a], v[b]); \
    v[b] = MAX (v[a], v[b]); v[a] = t; }
  GG_MEDIAN9 (GG_X)
#undef GG_X
  return v[4];
}

/* q: the qualifier's key (1 without one); kin: the key input */
G_GNUC_UNUSED static inline gfloat
gg_kfinal (const GgMatte * m, const GgKey * k, gfloat q, gboolean has_kin,
    gfloat kin, gfloat u, gfloat v, gfloat ar)
{
  gfloat key = 1.0f;
  if (m->qual > 0)
    key = gg_kclamp (q * k->q_gain + k->q_off);
  if (m->n_win > 0) {
    gfloat o = 1.0f;
    for (gint i = 0; i < m->n_win; i++)
      o *= 1.0f - gg_mwin (&m->win[i], u, v, ar);
    if (m->qual > 0 && k->q_mask)
      key = 1.0f - (1.0f - key) * o;
    else
      key *= 1.0f - o;
  }
  if (m->obj)
    key *= gg_obj_value (m->obj, u, v);
  if (has_kin) {
    const gfloat i = gg_kclamp ((k->in_inv ? 1.0f - kin : kin) * k->in_gain
        + k->in_off);
    if (k->in_mask && gg_matte_active (m))
      key = 1.0f - (1.0f - key) * (1.0f - i);
    else
      key *= i;
  }
  return gg_kclamp (key * k->out_gain + k->out_off);
}

/* Key Mixer: an input's code (mode + 4 when inverted) */
#define GG_KM_ADD 0
#define GG_KM_SUBTRACT 1
#define GG_KM_INTERSECT 2
#define GG_KM_INVERT 4

G_GNUC_UNUSED static inline gfloat
gg_kmix (gfloat acc, gfloat v, gint code, gboolean first)
{
  if (code >= GG_KM_INVERT) {
    v = 1.0f - v;
    code -= GG_KM_INVERT;
  }
  if (first)
    return v;
  return code == GG_KM_SUBTRACT ? acc * (1.0f - v)
      : code == GG_KM_INTERSECT ? acc * v
      : 1.0f - (1.0f - acc) * (1.0f - v);
}

#endif
