/* GPU Cine Studio - shared code of the colour-grade "corrector" node:
 * gccgrade (gstglgrade.c, GstGLFilter, GPU) and gcsgrade (gstcsgrade.c,
 * GstVideoFilter on RGBA, CPU). Both elements install their properties,
 * keep their parameters and derive the per-frame constants through this
 * header, so the two can never disagree on a name, a range, a default or
 * the maths. Header-only (static functions), like gstglyuvcommon.h.
 *
 * ------------------------------------------------------------------------
 * The maths (one node = one pass). Values are the frame's NON-LINEAR
 * R'G'B' in [0,1] (what glcolorconvert / videoconvert hand to the element),
 * per channel c in {r, g, b}, in this order:
 *
 *   1. white balance   r *= 1 + 0.2 * temperature
 *                      b *= 1 - 0.2 * temperature
 *                      g *= 1 - 0.2 * tint
 *   2. lift            L = lift-master + lift-c ;      y = L + x * (1 - L)
 *   3. gain            y *= gain-master * gain-c
 *   4. gamma           P = 2 ^ -(gamma-master + gamma-c) ; y = max (y, 0) ^ P
 *   5. offset          y += offset-master + offset-c
 *   6. contrast        y = (y - pivot) * contrast + pivot
 *   7. saturation      l = 0.2126 r + 0.7152 g + 0.0722 b   (of step 6's r,g,b)
 *                      y = l + (y - l) * saturation
 *   8. clamp to [0,1], then the curves: "curve-points" in exactly gcccurves'
 *      format and spline (gstcurvecommon.h), composed exactly as gcccurves
 *      composes them (each channel's own curve first, then the master curve
 *      on top - build_table()), looked up in a 256-entry table with linear
 *      interpolation between entries (table position = y * 255).
 *
 * Alpha passes through unchanged. Output = round (y * 255) for 8-bit
 * frames (the GL framebuffer's unorm conversion / the CPU element's own
 * rounding).
 *
 * Steps 1-6 only depend on the channel's own input value; the CPU element
 * evaluates them once per possible 8-bit input (256-entry float table per
 * channel) with gcc_grade_channel() below, the GPU evaluates the same float
 * expressions per pixel. Step 4 is skipped for a channel whose P == 1 (only
 * the max (y, 0) stays) so a neutral gamma never goes through pow().
 *
 * The curve table is stored as 8-bit values (RGBA8 texture on the GPU, so
 * it also works on GLES2 which has no float textures); the CPU element uses
 * the very same 8-bit table and interpolation, so both compute the same
 * thing. A curve set that is identity everywhere is not applied at all.
 *
 * Neutral parameters (every property at its default) are an exact identity:
 * both elements then pass the frame through untouched.
 * ------------------------------------------------------------------------
 */
#ifndef __GST_GRADE_COMMON_H__
#define __GST_GRADE_COMMON_H__

#include <gst/gst.h>
#include <math.h>
#include <string.h>

#include "gstcurvecommon.h"

/* Index 0 = master, 1..3 = r, g, b. */
typedef struct
{
  gdouble lift[4];
  gdouble gamma[4];
  gdouble gain[4];
  gdouble offset[4];
  gdouble contrast;
  gdouble pivot;
  gdouble saturation;
  gdouble temperature;
  gdouble tint;
  gchar *curve_points;
} GccGradeParams;

#define GCC_GRADE_DEFAULT_PIVOT 0.435
#define GCC_GRADE_DEFAULT_CURVES "m:0,0;1,1"

/* Property ids, relative to the element's own first id (the elements have
 * no other properties, so they use these directly). */
enum
{
  GCC_GRADE_PROP_0,
  GCC_GRADE_PROP_LIFT_M, GCC_GRADE_PROP_LIFT_R, GCC_GRADE_PROP_LIFT_G, GCC_GRADE_PROP_LIFT_B,
  GCC_GRADE_PROP_GAMMA_M, GCC_GRADE_PROP_GAMMA_R, GCC_GRADE_PROP_GAMMA_G, GCC_GRADE_PROP_GAMMA_B,
  GCC_GRADE_PROP_GAIN_M, GCC_GRADE_PROP_GAIN_R, GCC_GRADE_PROP_GAIN_G, GCC_GRADE_PROP_GAIN_B,
  GCC_GRADE_PROP_OFFSET_M, GCC_GRADE_PROP_OFFSET_R, GCC_GRADE_PROP_OFFSET_G, GCC_GRADE_PROP_OFFSET_B,
  GCC_GRADE_PROP_CONTRAST,
  GCC_GRADE_PROP_PIVOT,
  GCC_GRADE_PROP_SATURATION,
  GCC_GRADE_PROP_TEMPERATURE,
  GCC_GRADE_PROP_TINT,
  GCC_GRADE_PROP_CURVE_POINTS,
  GCC_GRADE_N_PROPS
};

G_GNUC_UNUSED static void
gcc_grade_params_init (GccGradeParams * p)
{
  memset (p, 0, sizeof (*p));
  for (int i = 0; i < 4; i++)
    p->gain[i] = 1.0;
  p->contrast = 1.0;
  p->pivot = GCC_GRADE_DEFAULT_PIVOT;
  p->saturation = 1.0;
  p->curve_points = g_strdup (GCC_GRADE_DEFAULT_CURVES);
}

G_GNUC_UNUSED static void
gcc_grade_params_clear (GccGradeParams * p)
{
  g_free (p->curve_points);
  p->curve_points = NULL;
}

/* Ranges are deliberately generous (GObject silently REJECTS an out-of-range
 * value and keeps the old one - see ClipEffects.cpp on the frei0r clamp);
 * the UI decides the useful slider ranges. */
G_GNUC_UNUSED static void
gcc_grade_install_properties (GObjectClass * klass)
{
  static const char *chan[4] = { "master", "r", "g", "b" };
  static const char *chan_nick[4] = { "master", "red", "green", "blue" };
  const GParamFlags f = (GParamFlags) (G_PARAM_READWRITE |
      G_PARAM_STATIC_STRINGS | GST_PARAM_CONTROLLABLE);

  for (int i = 0; i < 4; i++) {
    gchar *n;
    n = g_strdup_printf ("lift-%s", chan[i]);
    g_object_class_install_property (klass, GCC_GRADE_PROP_LIFT_M + i,
        g_param_spec_double (g_intern_string (n), "Lift", chan_nick[i],
            -2.0, 2.0, 0.0, (GParamFlags) (f & ~G_PARAM_STATIC_STRINGS)));
    g_free (n);
    n = g_strdup_printf ("gamma-%s", chan[i]);
    g_object_class_install_property (klass, GCC_GRADE_PROP_GAMMA_M + i,
        g_param_spec_double (g_intern_string (n), "Gamma",
            "exponent 2^-(gamma-master + gamma-c)", -8.0, 8.0, 0.0,
            (GParamFlags) (f & ~G_PARAM_STATIC_STRINGS)));
    g_free (n);
    n = g_strdup_printf ("gain-%s", chan[i]);
    g_object_class_install_property (klass, GCC_GRADE_PROP_GAIN_M + i,
        g_param_spec_double (g_intern_string (n), "Gain", chan_nick[i],
            0.0, 16.0, 1.0, (GParamFlags) (f & ~G_PARAM_STATIC_STRINGS)));
    g_free (n);
    n = g_strdup_printf ("offset-%s", chan[i]);
    g_object_class_install_property (klass, GCC_GRADE_PROP_OFFSET_M + i,
        g_param_spec_double (g_intern_string (n), "Offset", chan_nick[i],
            -2.0, 2.0, 0.0, (GParamFlags) (f & ~G_PARAM_STATIC_STRINGS)));
    g_free (n);
  }
  g_object_class_install_property (klass, GCC_GRADE_PROP_CONTRAST,
      g_param_spec_double ("contrast", "Contrast", "around pivot",
          0.0, 8.0, 1.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_PIVOT,
      g_param_spec_double ("pivot", "Pivot", "contrast pivot",
          0.0, 1.0, GCC_GRADE_DEFAULT_PIVOT, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_SATURATION,
      g_param_spec_double ("saturation", "Saturation", "Rec.709 luma based",
          0.0, 8.0, 1.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_TEMPERATURE,
      g_param_spec_double ("temperature", "Temperature",
          "r *= 1 + 0.2 t, b *= 1 - 0.2 t", -5.0, 5.0, 0.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_TINT,
      g_param_spec_double ("tint", "Tint", "g *= 1 - 0.2 tint",
          -5.0, 5.0, 0.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_CURVE_POINTS,
      g_param_spec_string ("curve-points", "Curve points",
          "Per-channel tonal curve control points, gcccurves' format: "
          "\"m:in,out;...|r:...|g:...|b:...\"", GCC_GRADE_DEFAULT_CURVES,
          (GParamFlags) (G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
}

G_GNUC_UNUSED static gdouble *
gcc_grade_double_slot (GccGradeParams * p, guint prop_id)
{
  if (prop_id >= GCC_GRADE_PROP_LIFT_M && prop_id <= GCC_GRADE_PROP_LIFT_B)
    return &p->lift[prop_id - GCC_GRADE_PROP_LIFT_M];
  if (prop_id >= GCC_GRADE_PROP_GAMMA_M && prop_id <= GCC_GRADE_PROP_GAMMA_B)
    return &p->gamma[prop_id - GCC_GRADE_PROP_GAMMA_M];
  if (prop_id >= GCC_GRADE_PROP_GAIN_M && prop_id <= GCC_GRADE_PROP_GAIN_B)
    return &p->gain[prop_id - GCC_GRADE_PROP_GAIN_M];
  if (prop_id >= GCC_GRADE_PROP_OFFSET_M && prop_id <= GCC_GRADE_PROP_OFFSET_B)
    return &p->offset[prop_id - GCC_GRADE_PROP_OFFSET_M];
  switch (prop_id) {
    case GCC_GRADE_PROP_CONTRAST: return &p->contrast;
    case GCC_GRADE_PROP_PIVOT: return &p->pivot;
    case GCC_GRADE_PROP_SATURATION: return &p->saturation;
    case GCC_GRADE_PROP_TEMPERATURE: return &p->temperature;
    case GCC_GRADE_PROP_TINT: return &p->tint;
    default: return NULL;
  }
}

/* Returns FALSE for an unknown id (caller warns). *curves_changed is set
 * when "curve-points" was written (the caller rebuilds its table). The
 * caller holds its own lock. */
G_GNUC_UNUSED static gboolean
gcc_grade_set_property (GccGradeParams * p, guint prop_id, const GValue * value,
    gboolean * curves_changed)
{
  if (prop_id == GCC_GRADE_PROP_CURVE_POINTS) {
    const gchar *s = g_value_get_string (value);
    g_free (p->curve_points);
    p->curve_points = g_strdup (s ? s : GCC_GRADE_DEFAULT_CURVES);
    if (curves_changed)
      *curves_changed = TRUE;
    return TRUE;
  }
  gdouble *slot = gcc_grade_double_slot (p, prop_id);
  if (!slot)
    return FALSE;
  *slot = g_value_get_double (value);
  return TRUE;
}

G_GNUC_UNUSED static gboolean
gcc_grade_get_property (GccGradeParams * p, guint prop_id, GValue * value)
{
  if (prop_id == GCC_GRADE_PROP_CURVE_POINTS) {
    g_value_set_string (value, p->curve_points);
    return TRUE;
  }
  gdouble *slot = gcc_grade_double_slot (p, prop_id);
  if (!slot)
    return FALSE;
  g_value_set_double (value, *slot);
  return TRUE;
}

/* Sets one parameter by its property name - what the grade graph elements
 * (gstgradegraphcommon.h) use for a corrector node's JSON params. Same
 * names and ranges as gcc_grade_install_properties(); like a GObject
 * property write, a value outside the range is REJECTED (the parameter keeps
 * its value) so a node in a graph computes exactly what the standalone
 * gccgrade/gcsgrade element computes for the same params. Returns FALSE for
 * an unknown name or a rejected value. */
G_GNUC_UNUSED static gboolean
gcc_grade_set_double_by_name (GccGradeParams * p, const gchar * name, gdouble v)
{
  static const struct
  {
    const char *prefix;
    guint base;
    gdouble lo, hi;
  } groups[] = {
    { "lift-", GCC_GRADE_PROP_LIFT_M, -2.0, 2.0 },
    { "gamma-", GCC_GRADE_PROP_GAMMA_M, -8.0, 8.0 },
    { "gain-", GCC_GRADE_PROP_GAIN_M, 0.0, 16.0 },
    { "offset-", GCC_GRADE_PROP_OFFSET_M, -2.0, 2.0 },
  };
  static const struct
  {
    const char *name;
    guint id;
    gdouble lo, hi;
  } singles[] = {
    { "contrast", GCC_GRADE_PROP_CONTRAST, 0.0, 8.0 },
    { "pivot", GCC_GRADE_PROP_PIVOT, 0.0, 1.0 },
    { "saturation", GCC_GRADE_PROP_SATURATION, 0.0, 8.0 },
    { "temperature", GCC_GRADE_PROP_TEMPERATURE, -5.0, 5.0 },
    { "tint", GCC_GRADE_PROP_TINT, -5.0, 5.0 },
  };
  static const char *chan[4] = { "master", "r", "g", "b" };
  guint id = 0;
  gdouble lo = 0.0, hi = 0.0;

  if (!name)
    return FALSE;
  for (guint i = 0; i < G_N_ELEMENTS (groups) && !id; i++) {
    gsize n = strlen (groups[i].prefix);
    if (strncmp (name, groups[i].prefix, n) != 0)
      continue;
    for (guint c = 0; c < 4; c++) {
      if (strcmp (name + n, chan[c]) == 0) {
        id = groups[i].base + c;
        lo = groups[i].lo;
        hi = groups[i].hi;
        break;
      }
    }
  }
  for (guint i = 0; i < G_N_ELEMENTS (singles) && !id; i++) {
    if (strcmp (name, singles[i].name) == 0) {
      id = singles[i].id;
      lo = singles[i].lo;
      hi = singles[i].hi;
    }
  }
  if (!id || !(v >= lo && v <= hi))
    return FALSE;
  gdouble *slot = gcc_grade_double_slot (p, id);
  if (!slot)
    return FALSE;
  *slot = v;
  return TRUE;
}

/* ---- derived per-frame constants (float, as the GPU uses them) ---- */

typedef struct
{
  gfloat wb[3];          /* step 1 multipliers */
  gfloat lift[3];        /* L per channel */
  gfloat gain[3];        /* gain-master * gain-c */
  gfloat power[3];       /* P per channel */
  gfloat use_pow[3];     /* 1 = apply pow (P != 1), 0 = skip */
  gfloat offset[3];
  gfloat contrast, pivot, saturation;
  gboolean neutral;      /* every number at its default (curves separate) */
} GccGradeConsts;

G_GNUC_UNUSED static void
gcc_grade_derive (const GccGradeParams * p, GccGradeConsts * k)
{
  const gdouble t = p->temperature, ti = p->tint;
  k->wb[0] = (gfloat) (1.0 + 0.2 * t);
  k->wb[1] = (gfloat) (1.0 - 0.2 * ti);
  k->wb[2] = (gfloat) (1.0 - 0.2 * t);
  gboolean neutral = t == 0.0 && ti == 0.0;
  for (int c = 0; c < 3; c++) {
    const gdouble L = p->lift[0] + p->lift[c + 1];
    const gdouble G = p->gain[0] * p->gain[c + 1];
    const gdouble ge = p->gamma[0] + p->gamma[c + 1];
    const gdouble O = p->offset[0] + p->offset[c + 1];
    k->lift[c] = (gfloat) L;
    k->gain[c] = (gfloat) G;
    k->power[c] = (gfloat) pow (2.0, -ge);
    k->use_pow[c] = ge != 0.0 ? 1.0f : 0.0f;
    k->offset[c] = (gfloat) O;
    if (L != 0.0 || G != 1.0 || ge != 0.0 || O != 0.0)
      neutral = FALSE;
  }
  k->contrast = (gfloat) p->contrast;
  k->pivot = (gfloat) p->pivot;
  k->saturation = (gfloat) p->saturation;
  if (p->contrast != 1.0 || p->saturation != 1.0)
    neutral = FALSE;
  /* pivot alone changes nothing while contrast == 1 */
  k->neutral = neutral;
}

/* Steps 1-6 for channel c (0=r, 1=g, 2=b) on input x in [0,1]. Written as
 * the same float operations, in the same order, as the GLSL in
 * gstglgrade.c. */
G_GNUC_UNUSED static gfloat
gcc_grade_channel (const GccGradeConsts * k, int c, gfloat x)
{
  gfloat y = x * k->wb[c];
  y = k->lift[c] + y * (1.0f - k->lift[c]);
  y = y * k->gain[c];
  y = y > 0.0f ? y : 0.0f;
  if (k->use_pow[c] > 0.5f)
    y = powf (y, k->power[c]);
  y = y + k->offset[c];
  y = (y - k->pivot) * k->contrast + k->pivot;
  return y;
}

/* The 256-entry composed curve table (gcccurves' build_table()) as RGBA8
 * (alpha 255). Returns TRUE when it is the identity (table[i] == i for every
 * channel), i.e. the curves stage can be skipped. */
G_GNUC_UNUSED static gboolean
gcc_grade_build_curve_table (const gchar * spec, guint8 * rgba_out)
{
  gfloat t[CURVE_TABLE_SIZE * 3];
  gboolean identity = TRUE;
  build_table (spec, t);
  for (int i = 0; i < CURVE_TABLE_SIZE; i++) {
    for (int c = 0; c < 3; c++) {
      gfloat v = t[i * 3 + c];
      v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
      guint8 b = (guint8) floorf (v * 255.0f + 0.5f);
      rgba_out[i * 4 + c] = b;
      if (b != i)
        identity = FALSE;
    }
    rgba_out[i * 4 + 3] = 255;
  }
  return identity;
}

#endif
