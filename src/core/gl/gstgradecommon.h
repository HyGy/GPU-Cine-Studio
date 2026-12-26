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
 *   7. lum mix         (only when lum-mix > 0 and some channel-specific
 *                      adjustment exists) m = lum-mix / 100,
 *                      R_c = steps 2-6 with the MASTER values only (no white
 *                            balance, no -r/-g/-b part) on the input x_c,
 *                      y += m * (Lum (R) + o - Lum (y))   (all three channels)
 *                      o = contrast * Lum (offset-r, offset-g, offset-b): the
 *                      Offset wheel is never compensated (Resolve's manual)
 *                      i.e. the per-channel adjustments (white balance, the
 *                      -r/-g/-b lift/gamma/gain) keep the luma the
 *                      master-only grade would have.
 *  7a. Y               (lift-y, gamma-y, gain-y: Resolve's Y values, only when
 *                      one is set and lum-mix > 0) l = Lum (y),
 *                      Y = steps 2-4 with the -y values on l,
 *                      y += m * (Y - l)                   (all three channels)
 *                      so only the brightness changes; lum-mix 0 turns it off,
 *                      as in Resolve. The place in the order is ours.
 *  7b. log wheels      (only when one of them is not 0) per channel, all three
 *                      read the same y; s = log-<wheel>-master + log-<wheel>-c,
 *                      lo = min (log-low-range, log-high-range), hi =
 *                      log-high-range, K (x) = max (x, 0) with a round knee
 *                      of +-0.06: (x + 0.06)^2 / 0.24 inside it
 *                      y += g * K (lo - y)                 (shadow)
 *                           g = 0.95 s (s <= 1), for s < 0: s / lo
 *                      y += 0.75 * s * (hi - lo) * (4 u (1 - u))^1.5
 *                           a = lo - 0.073, b = hi + 0.047,
 *                           u = clamp ((y - a) / (b - a), 0, 1)     (midtone)
 *                      y += g * K (y - hi)                 (highlight)
 *                           g = s / (1 - hi), for s < 0: 0.99 s (s >= -1)
 *                      Measured on stills of DaVinci Resolve (2026-12-24, a
 *                      grey / colour ramp, wheels at +0.20: Shadow at Low
 *                      Range 0.333 and 0.200, Midtone at 0.333 and 0.200,
 *                      Highlights at High Range 0.550 and 0.700 and at -0.20):
 *                      within 2/255 everywhere. Ours, not measured: negative
 *                      Shadow (taken as the mirror of positive Highlights),
 *                      the limits on s (they keep the tones in order; lo and
 *                      1 - hi count as at least 0.05 in the divisions), and
 *                      the place in the order.
 *   8. shadows /       l = clamp (Lum (y), 0, 1),  S = shadows / 100,
 *      highlights      H = highlights / 100
 *                      d = l < 0.5 ? S * l * (1 - 2 l)^2
 *                                  : H * (1 - l) * (2 l - 1)^2
 *                      y += d                             (all three channels)
 *   9. hue             rotation by `hue` degrees around the Rec.709 luma axis:
 *                      Cb = (b - Lum) / 1.8556, Cr = (r - Lum) / 1.5748 are
 *                      rotated (+ = red towards yellow), Lum kept;
 *                      y = M (hue) * y, a 3x3 matrix (gcc_grade_hue_matrix())
 *  10. saturation      l = Lum (y);  y = l + (y - l) * saturation
 *  11. color boost     B = color-boost / 100,
 *                      c = clamp (max (r,g,b) - min (r,g,b), 0, 1)
 *                      f = 1 + B * (B >= 0 ? 1 - c : c)
 *                      l = Lum (y);  y = l + (y - l) * f
 *                      (+: raises the saturation of low-saturation pixels,
 *                       vibrance-like; -: lowers that of saturated ones)
 * 11b. RGB mixer      (only when one of its values is not at its default)
 *                      y = M * y, M[out][in] = mix-<out>-<in> (default: the
 *                      identity). mix-lum 1 (default, Resolve's Preserve
 *                      Luminance) keeps Lum: Lum (y) - Lum (M y) is added to
 *                      all three. mix-mono 1 (Monochrome): all three =
 *                      mono-r r + mono-g g + mono-b b (default: Lum) and
 *                      neither mix-<out>-<in> nor mix-lum is used. One 3x3
 *                      matrix in every case (gcc_grade_mix_matrix ()). What
 *                      the controls mean is in Resolve's manual; that the
 *                      luma is kept per pixel by an equal shift, and the
 *                      place in the order, are ours.
 *  12. clamp to [0,1], then the curves: "curve-points" in exactly gcccurves'
 *      format and spline (gstcurvecommon.h), composed exactly as gcccurves
 *      composes them (each channel's own curve first, then the master curve
 *      on top - build_table()), looked up in a 256-entry table with linear
 *      interpolation between entries (table position = y * 255).
 *      curve-intensity-<master|r|g|b> (0..100, default 100) mixes each curve
 *      with "no curve" (Resolve's curve intensity sliders): it is baked into
 *      the table (build_table_mix()).
 *      Then lum mix again, when an r / g / b curve is used and lum-mix > 0:
 *                      v += m * (Lum (M) - Lum (v)), M_c = the master curve
 *                      alone on y_c: those curves keep the luma too.
 *      Then the luma curve Y, section "y:" of "curve-points" (Resolve's Y
 *      curve with the gang off: brightness only; the ganged Y curve is the
 *      master one), when it is not the identity:
 *                      l = clamp (Lum (v), 0, 1);  v += Y (l) - l
 *                                                 (all three channels)
 *      so the colour differences stay exactly as they were. It is the
 *      table's 4th lane, mixed with curve-intensity-master like the master
 *      curve and with lum-mix (a Y-only change, 0 = off), and v is clamped to [0,1] after it (by step 13 when that runs).
 *  13. soft clip       (only when one of its values is not at its default)
 *                      per channel, on the curves' result v plus what step
 *                      12's clamp cut off (e = y - clamp (y, 0, 1), so High /
 *                      Low Soft bring over-range detail back):
 *                      lo = (clip-low - 50) / 100, hi = 1 + (clip-high - 50) / 100
 *                      wl, wh = clip-low-soft, clip-high-soft / 100 * (hi - lo) / 2
 *                      v > hi - wh:  v = hi - wh * exp (-(v - (hi - wh)) / wh)
 *                      v < lo + wl:  v = lo + wl * exp (-((lo + wl) - v) / wl)
 *                      (w = 0: a hard clip at hi / lo), then clamp to [0,1].
 *                      Resolve (manual, "Soft Clip Controls"): High / Low are
 *                      the levels the signal is clipped at, High / Low Soft
 *                      where compression begins before them, 0 = none. The
 *                      0..100 scale of the levels and the knee's shape are
 *                      ours. A curve whose ends are not at 0 / 1 keeps them as
 *                      the limits, so Soft 0 is exactly the plain clamp.
 *
 * Lum (c) = 0.2126 r + 0.7152 g + 0.0722 b (Rec.709 luma weights, on the
 * non-linear values, like the saturation step always did).
 *
 * Steps 7b, 8, 9 and 11 are skipped entirely at their default (shadows 0,
 * highlights 0, hue 0, color-boost 0); step 7 at lum-mix 0 and whenever the
 * node has no per-channel adjustment (white balance, -r/-g/-b). lum-mix
 * defaults to 100 like Resolve, so a node WITH per-channel adjustments and
 * no "lum-mix" key looks different from before lum-mix existed (a user
 * decision, 2026-12-19: the feature had not been used yet); lum-mix 0
 * reproduces the old output exactly.
 *
 * DaVinci Resolve's Primaries "adjustment controls" these follow (Resolve
 * does not publish its formulas; what is ours is marked):
 *  - Hue: Resolve 0..100, 50 = none, the full range rotating all hues once
 *    around the colour wheel -> hue = (resolve - 50) * 3.6 degrees. The
 *    luma-preserving YCbCr rotation is ours; the direction (+ = red towards
 *    yellow) is not verified against Resolve.
 *  - Lum Mix: in Resolve, by default (100) adjusting one RGB channel in the
 *    Primaries / Curves makes the other two compensate so the luminance
 *    stays constant; at 0 the channels are independent (Colorist Guide 20,
 *    lesson 2, "Lum Mix down to 0"). Here the compensation covers the
 *    corrector's own per-channel controls (white balance, -r/-g/-b lift /
 *    gamma / gain) and the per-channel curves, not Offset; it also scales the
 *    Y-only changes (lift-y / gamma-y / gain-y, the luma curve), as the
 *    manual describes it.
 *    Default 100, as in Resolve (0 = independent channels, the behaviour
 *    before lum-mix existed).
 *  - Color Boost: Resolve's vibrance-like boost of low-saturation regions
 *    (negative: lowers the saturation of highly saturated regions). The
 *    chroma measure (max - min) and the linear weight are ours.
 *  - Shadows / Highlights: Resolve's tonal-range lift/drop of the darkest /
 *    brightest areas. The fall-off curves are ours: zero at black/white and
 *    at mid grey (0.5), peak +-0.074 at luma 1/6 resp. 5/6 at +-100, black
 *    and white points unchanged, monotonic over the whole -100..100 range.
 *  - Mid/Detail is a spatial operation (it needs a blurred copy of the
 *    picture): only the graph elements have it (gstgradegraphcommon.h).
 *
 * Alpha passes through unchanged. Output = round (y * 255) for 8-bit
 * frames (the GL framebuffer's unorm conversion / the CPU element's own
 * rounding).
 *
 * Steps 1-6 (and step 7's master-only R_c) only depend on the channel's own
 * input value; the CPU element evaluates them once per possible 8-bit input
 * (256-entry float table per channel) with gcc_grade_channel() /
 * gcc_grade_ref() below, the GPU evaluates the same float expressions per
 * pixel. Steps 7-11 are written once in C (gcc_grade_mid(),
 * gcc_grade_boost()) and once in GLSL (GCC_GRADE_GLSL below, shared by both
 * GL elements), in the same float operations and order. Step 4 is skipped for a channel whose P == 1 (only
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
  gdouble hue;                  /* degrees */
  gdouble lum_mix;              /* 0..100 */
  gdouble color_boost;          /* -100..100 */
  gdouble shadows;              /* -100..100 */
  gdouble highlights;           /* -100..100 */
  gdouble log_wheel[3][4];      /* shadow, midtone, highlight; -2..2 */
  gdouble log_low, log_high;    /* 0..1 */
  gdouble y_only[3];            /* lift-y, gamma-y, gain-y */
  gdouble mix[3][3];            /* [out][in], -2..2 */
  gdouble mono[3];              /* -2..2 */
  gdouble mix_mono, mix_lum;    /* switches, 0 or 1 */
  /* index 0 = master, 1..3 = r, g, b (the clip ones use 1..3 only) */
  gdouble curve_intensity[4];   /* 0..100 */
  gdouble clip_low[4];          /* 0..100, 50 = level 0 */
  gdouble clip_high[4];         /* 0..100, 50 = level 1 */
  gdouble clip_low_soft[4];     /* 0..100 */
  gdouble clip_high_soft[4];    /* 0..100 */
  gchar *curve_points;
} GccGradeParams;

#define GCC_GRADE_DEFAULT_PIVOT 0.435
#define GCC_GRADE_DEFAULT_CURVES "m:0,0;1,1"
#define GCC_GRADE_DEFAULT_LUM_MIX 100.0
#define GCC_GRADE_DEFAULT_LOG_LOW 0.333
#define GCC_GRADE_DEFAULT_LOG_HIGH 0.55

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
  GCC_GRADE_PROP_HUE,
  GCC_GRADE_PROP_LUM_MIX,
  GCC_GRADE_PROP_COLOR_BOOST,
  GCC_GRADE_PROP_SHADOWS,
  GCC_GRADE_PROP_HIGHLIGHTS,
  /* master, r, g, b */
  GCC_GRADE_PROP_CURVE_INTENSITY,
  GCC_GRADE_PROP_CURVE_INTENSITY_LAST = GCC_GRADE_PROP_CURVE_INTENSITY + 3,
  /* r, g, b */
  GCC_GRADE_PROP_CLIP_LOW,
  GCC_GRADE_PROP_CLIP_LOW_LAST = GCC_GRADE_PROP_CLIP_LOW + 2,
  GCC_GRADE_PROP_CLIP_HIGH,
  GCC_GRADE_PROP_CLIP_HIGH_LAST = GCC_GRADE_PROP_CLIP_HIGH + 2,
  GCC_GRADE_PROP_CLIP_LOW_SOFT,
  GCC_GRADE_PROP_CLIP_LOW_SOFT_LAST = GCC_GRADE_PROP_CLIP_LOW_SOFT + 2,
  GCC_GRADE_PROP_CLIP_HIGH_SOFT,
  GCC_GRADE_PROP_CLIP_HIGH_SOFT_LAST = GCC_GRADE_PROP_CLIP_HIGH_SOFT + 2,
  /* shadow, midtone, highlight; each master, r, g, b */
  GCC_GRADE_PROP_LOG_WHEEL,
  GCC_GRADE_PROP_LOG_WHEEL_LAST = GCC_GRADE_PROP_LOG_WHEEL + 11,
  GCC_GRADE_PROP_LOG_LOW,
  GCC_GRADE_PROP_LOG_HIGH,
  GCC_GRADE_PROP_LIFT_Y,
  GCC_GRADE_PROP_GAMMA_Y,
  GCC_GRADE_PROP_GAIN_Y,
  /* out r: in r, g, b; out g ...; out b ... */
  GCC_GRADE_PROP_MIX,
  GCC_GRADE_PROP_MIX_LAST = GCC_GRADE_PROP_MIX + 8,
  GCC_GRADE_PROP_MONO,
  GCC_GRADE_PROP_MONO_LAST = GCC_GRADE_PROP_MONO + 2,
  GCC_GRADE_PROP_MIX_MONO,
  GCC_GRADE_PROP_MIX_LUM,
  GCC_GRADE_N_PROPS
};

/* Rec.709 luma: a Monochrome that is not set yet looks like saturation 0 */
G_GNUC_UNUSED static const gdouble gcc_grade_mono_default[3] = { 0.2126, 0.7152, 0.0722 };

G_GNUC_UNUSED static void
gcc_grade_params_init (GccGradeParams * p)
{
  memset (p, 0, sizeof (*p));
  for (int i = 0; i < 4; i++) {
    p->gain[i] = 1.0;
    p->curve_intensity[i] = 100.0;
    p->clip_low[i] = p->clip_high[i] = 50.0;
  }
  p->contrast = 1.0;
  p->pivot = GCC_GRADE_DEFAULT_PIVOT;
  p->saturation = 1.0;
  p->lum_mix = GCC_GRADE_DEFAULT_LUM_MIX;
  p->y_only[2] = 1.0;
  for (int i = 0; i < 3; i++) {
    p->mix[i][i] = 1.0;
    p->mono[i] = gcc_grade_mono_default[i];
  }
  p->mix_lum = 1.0;
  p->log_low = GCC_GRADE_DEFAULT_LOG_LOW;
  p->log_high = GCC_GRADE_DEFAULT_LOG_HIGH;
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
          "\"m:in,out;...|r:...|g:...|b:...\", plus \"y:...\" = luma only", GCC_GRADE_DEFAULT_CURVES,
          (GParamFlags) (G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
  g_object_class_install_property (klass, GCC_GRADE_PROP_HUE,
      g_param_spec_double ("hue", "Hue", "hue rotation in degrees, luma kept",
          -180.0, 180.0, 0.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_LUM_MIX,
      g_param_spec_double ("lum-mix", "Lum Mix",
          "luma compensation of the per-channel adjustments (0 = none)",
          0.0, 100.0, GCC_GRADE_DEFAULT_LUM_MIX, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_COLOR_BOOST,
      g_param_spec_double ("color-boost", "Color Boost",
          "saturation of low-saturation pixels (vibrance)",
          -100.0, 100.0, 0.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_SHADOWS,
      g_param_spec_double ("shadows", "Shadows", "lift / drop the shadows",
          -100.0, 100.0, 0.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_HIGHLIGHTS,
      g_param_spec_double ("highlights", "Highlights",
          "lift / drop the highlights", -100.0, 100.0, 0.0, f));
  for (int i = 0; i < 12; i++) {
    static const char *wheel[3] = { "log-shadow-", "log-midtone-", "log-highlight-" };
    gchar *n = g_strconcat (wheel[i / 4], chan[i % 4], NULL);
    g_object_class_install_property (klass, GCC_GRADE_PROP_LOG_WHEEL + i,
        g_param_spec_double (g_intern_string (n), "Log wheel", chan_nick[i % 4],
            -2.0, 2.0, 0.0, (GParamFlags) (f & ~G_PARAM_STATIC_STRINGS)));
    g_free (n);
  }
  g_object_class_install_property (klass, GCC_GRADE_PROP_LOG_LOW,
      g_param_spec_double ("log-low-range", "Low Range",
          "where the log shadows end", 0.0, 1.0, GCC_GRADE_DEFAULT_LOG_LOW, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_LOG_HIGH,
      g_param_spec_double ("log-high-range", "High Range",
          "where the log highlights begin", 0.0, 1.0,
          GCC_GRADE_DEFAULT_LOG_HIGH, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_LIFT_Y,
      g_param_spec_double ("lift-y", "Lift Y", "lift of the luma only",
          -2.0, 2.0, 0.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_GAMMA_Y,
      g_param_spec_double ("gamma-y", "Gamma Y", "gamma of the luma only",
          -8.0, 8.0, 0.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_GAIN_Y,
      g_param_spec_double ("gain-y", "Gain Y", "gain of the luma only",
          0.0, 16.0, 1.0, f));
  for (int i = 0; i < 12; i++) {
    gchar *n = i < 9 ? g_strconcat ("mix-", chan[i / 3 + 1], "-", chan[i % 3 + 1], NULL)
        : g_strconcat ("mono-", chan[i - 8], NULL);
    g_object_class_install_property (klass, GCC_GRADE_PROP_MIX + i,
        g_param_spec_double (g_intern_string (n), "RGB mixer",
            i < 9 ? "how much of the 2nd channel goes into the 1st"
            : "how much of the channel goes into the monochrome picture",
            -2.0, 2.0, i >= 9 ? gcc_grade_mono_default[i - 9] : i % 4 == 0 ? 1.0 : 0.0,
            (GParamFlags) (f & ~G_PARAM_STATIC_STRINGS)));
    g_free (n);
  }
  g_object_class_install_property (klass, GCC_GRADE_PROP_MIX_MONO,
      g_param_spec_double ("mix-mono", "Monochrome",
          "1 = the mono- values make one grey picture", 0.0, 1.0, 0.0, f));
  g_object_class_install_property (klass, GCC_GRADE_PROP_MIX_LUM,
      g_param_spec_double ("mix-lum", "Preserve Luminance",
          "1 = the mix- values do not change the luma", 0.0, 1.0, 1.0, f));
  {
    static const struct
    {
      const char *prefix, *nick, *blurb;
      guint base;
      int first;                /* 0 = master r g b, 1 = r g b */
      gdouble def;
    } g[] = {
      { "curve-intensity-", "Curve intensity", "how much of the curve is used",
          GCC_GRADE_PROP_CURVE_INTENSITY, 0, 100.0 },
      { "clip-low-", "Soft clip low", "low clip level (50 = black)",
          GCC_GRADE_PROP_CLIP_LOW, 1, 50.0 },
      { "clip-high-", "Soft clip high", "high clip level (50 = white)",
          GCC_GRADE_PROP_CLIP_HIGH, 1, 50.0 },
      { "clip-low-soft-", "Soft clip low soft", "knee above the low level",
          GCC_GRADE_PROP_CLIP_LOW_SOFT, 1, 0.0 },
      { "clip-high-soft-", "Soft clip high soft", "knee below the high level",
          GCC_GRADE_PROP_CLIP_HIGH_SOFT, 1, 0.0 },
    };
    for (guint j = 0; j < G_N_ELEMENTS (g); j++)
      for (int i = g[j].first; i < 4; i++) {
        gchar *n = g_strconcat (g[j].prefix, chan[i], NULL);
        g_object_class_install_property (klass, g[j].base + i - g[j].first,
            g_param_spec_double (g_intern_string (n), g[j].nick, g[j].blurb,
                0.0, 100.0, g[j].def,
                (GParamFlags) (f & ~G_PARAM_STATIC_STRINGS)));
        g_free (n);
      }
  }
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
  if (prop_id >= GCC_GRADE_PROP_CURVE_INTENSITY
      && prop_id <= GCC_GRADE_PROP_CURVE_INTENSITY_LAST)
    return &p->curve_intensity[prop_id - GCC_GRADE_PROP_CURVE_INTENSITY];
  if (prop_id >= GCC_GRADE_PROP_CLIP_LOW
      && prop_id <= GCC_GRADE_PROP_CLIP_LOW_LAST)
    return &p->clip_low[prop_id - GCC_GRADE_PROP_CLIP_LOW + 1];
  if (prop_id >= GCC_GRADE_PROP_CLIP_HIGH
      && prop_id <= GCC_GRADE_PROP_CLIP_HIGH_LAST)
    return &p->clip_high[prop_id - GCC_GRADE_PROP_CLIP_HIGH + 1];
  if (prop_id >= GCC_GRADE_PROP_CLIP_LOW_SOFT
      && prop_id <= GCC_GRADE_PROP_CLIP_LOW_SOFT_LAST)
    return &p->clip_low_soft[prop_id - GCC_GRADE_PROP_CLIP_LOW_SOFT + 1];
  if (prop_id >= GCC_GRADE_PROP_CLIP_HIGH_SOFT
      && prop_id <= GCC_GRADE_PROP_CLIP_HIGH_SOFT_LAST)
    return &p->clip_high_soft[prop_id - GCC_GRADE_PROP_CLIP_HIGH_SOFT + 1];
  if (prop_id >= GCC_GRADE_PROP_LOG_WHEEL
      && prop_id <= GCC_GRADE_PROP_LOG_WHEEL_LAST) {
    const guint i = prop_id - GCC_GRADE_PROP_LOG_WHEEL;
    return &p->log_wheel[i / 4][i % 4];
  }
  if (prop_id >= GCC_GRADE_PROP_MIX && prop_id <= GCC_GRADE_PROP_MIX_LAST) {
    const guint i = prop_id - GCC_GRADE_PROP_MIX;
    return &p->mix[i / 3][i % 3];
  }
  if (prop_id >= GCC_GRADE_PROP_MONO && prop_id <= GCC_GRADE_PROP_MONO_LAST)
    return &p->mono[prop_id - GCC_GRADE_PROP_MONO];
  switch (prop_id) {
    case GCC_GRADE_PROP_CONTRAST: return &p->contrast;
    case GCC_GRADE_PROP_PIVOT: return &p->pivot;
    case GCC_GRADE_PROP_SATURATION: return &p->saturation;
    case GCC_GRADE_PROP_TEMPERATURE: return &p->temperature;
    case GCC_GRADE_PROP_TINT: return &p->tint;
    case GCC_GRADE_PROP_HUE: return &p->hue;
    case GCC_GRADE_PROP_LUM_MIX: return &p->lum_mix;
    case GCC_GRADE_PROP_COLOR_BOOST: return &p->color_boost;
    case GCC_GRADE_PROP_SHADOWS: return &p->shadows;
    case GCC_GRADE_PROP_HIGHLIGHTS: return &p->highlights;
    case GCC_GRADE_PROP_LOG_LOW: return &p->log_low;
    case GCC_GRADE_PROP_LOG_HIGH: return &p->log_high;
    case GCC_GRADE_PROP_LIFT_Y: return &p->y_only[0];
    case GCC_GRADE_PROP_GAMMA_Y: return &p->y_only[1];
    case GCC_GRADE_PROP_GAIN_Y: return &p->y_only[2];
    case GCC_GRADE_PROP_MIX_MONO: return &p->mix_mono;
    case GCC_GRADE_PROP_MIX_LUM: return &p->mix_lum;
    default: return NULL;
  }
}

/* Returns FALSE for an unknown id (caller warns). *curves_changed is set
 * when "curve-points", a curve intensity or lum-mix was written (the caller rebuilds
 * its table). The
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
  if (curves_changed && ((prop_id >= GCC_GRADE_PROP_CURVE_INTENSITY
              && prop_id <= GCC_GRADE_PROP_CURVE_INTENSITY_LAST)
          || prop_id == GCC_GRADE_PROP_LUM_MIX))
    *curves_changed = TRUE;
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
    guint first;                /* 0 = master r g b, 1 = r g b */
    gdouble lo, hi;
  } groups[] = {
    { "lift-", GCC_GRADE_PROP_LIFT_M, 0, -2.0, 2.0 },
    { "gamma-", GCC_GRADE_PROP_GAMMA_M, 0, -8.0, 8.0 },
    { "gain-", GCC_GRADE_PROP_GAIN_M, 0, 0.0, 16.0 },
    { "offset-", GCC_GRADE_PROP_OFFSET_M, 0, -2.0, 2.0 },
    { "curve-intensity-", GCC_GRADE_PROP_CURVE_INTENSITY, 0, 0.0, 100.0 },
    { "clip-low-", GCC_GRADE_PROP_CLIP_LOW, 1, 0.0, 100.0 },
    { "clip-high-", GCC_GRADE_PROP_CLIP_HIGH, 1, 0.0, 100.0 },
    { "clip-low-soft-", GCC_GRADE_PROP_CLIP_LOW_SOFT, 1, 0.0, 100.0 },
    { "clip-high-soft-", GCC_GRADE_PROP_CLIP_HIGH_SOFT, 1, 0.0, 100.0 },
    { "log-shadow-", GCC_GRADE_PROP_LOG_WHEEL, 0, -2.0, 2.0 },
    { "log-midtone-", GCC_GRADE_PROP_LOG_WHEEL + 4, 0, -2.0, 2.0 },
    { "log-highlight-", GCC_GRADE_PROP_LOG_WHEEL + 8, 0, -2.0, 2.0 },
    { "mix-r-", GCC_GRADE_PROP_MIX, 1, -2.0, 2.0 },
    { "mix-g-", GCC_GRADE_PROP_MIX + 3, 1, -2.0, 2.0 },
    { "mix-b-", GCC_GRADE_PROP_MIX + 6, 1, -2.0, 2.0 },
    { "mono-", GCC_GRADE_PROP_MONO, 1, -2.0, 2.0 },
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
    { "hue", GCC_GRADE_PROP_HUE, -180.0, 180.0 },
    { "lum-mix", GCC_GRADE_PROP_LUM_MIX, 0.0, 100.0 },
    { "color-boost", GCC_GRADE_PROP_COLOR_BOOST, -100.0, 100.0 },
    { "shadows", GCC_GRADE_PROP_SHADOWS, -100.0, 100.0 },
    { "highlights", GCC_GRADE_PROP_HIGHLIGHTS, -100.0, 100.0 },
    { "log-low-range", GCC_GRADE_PROP_LOG_LOW, 0.0, 1.0 },
    { "log-high-range", GCC_GRADE_PROP_LOG_HIGH, 0.0, 1.0 },
    { "lift-y", GCC_GRADE_PROP_LIFT_Y, -2.0, 2.0 },
    { "gamma-y", GCC_GRADE_PROP_GAMMA_Y, -8.0, 8.0 },
    { "gain-y", GCC_GRADE_PROP_GAIN_Y, 0.0, 16.0 },
    { "mix-mono", GCC_GRADE_PROP_MIX_MONO, 0.0, 1.0 },
    { "mix-lum", GCC_GRADE_PROP_MIX_LUM, 0.0, 1.0 },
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
    for (guint c = groups[i].first; c < 4; c++) {
      if (strcmp (name + n, chan[c]) == 0) {
        id = groups[i].base + c - groups[i].first;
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
  /* step 7: master-only lift/gain/power/offset of the lum-mix reference */
  gfloat use_lummix, lummix;
  gfloat offlum;                /* the Offset wheel's own part of the luma */
  gfloat use_y, ylift, ygain, ypower;   /* step 7a */
  gfloat mlift, mgain, mpower, muse_pow, moffset;
  /* step 7b: strengths per channel, ranges, the midtone band's start and
   * 1 / its width */
  gfloat use_log, log_sh[3], log_mid[3], log_hi[3];
  gfloat log_lo, log_up, log_a, log_iw;
  gfloat use_tonal, shadows, highlights;        /* step 8, -1..1 */
  gfloat use_hue, hue[9];                       /* step 9, row-major */
  gfloat use_boost, boost;                      /* step 11, -1..1 */
  gfloat use_mix, mix[9];                       /* step 11b, row-major */
  /* step 13: levels, knee widths, and whether the cut-off part is added
   * (0 where the curve does not rise from its first to its last entry) */
  gfloat use_clip, clip_lo[3], clip_hi[3], clip_wl[3], clip_wh[3], clip_ext[3];
  gfloat use_luma;       /* step 12's luma curve is not the identity */
  gfloat use_curvelum;   /* step 12: lum mix of the r / g / b curves */
  gboolean neutral;      /* every number at its default (curves separate) */
} GccGradeConsts;

/* Whether gcc_grade_mid () has anything to do. */
G_GNUC_UNUSED static inline gboolean
gcc_grade_has_mid (const GccGradeConsts * k)
{
  return k->use_lummix > 0.5f || k->use_y > 0.5f || k->use_log > 0.5f
      || k->use_tonal > 0.5f || k->use_hue > 0.5f;
}

/* The step 9 matrix: rotation of (Cb, Cr) by `deg` around the Rec.709 luma
 * axis, as an RGB -> RGB matrix (row-major, double maths, then float). */
G_GNUC_UNUSED static void
gcc_grade_hue_matrix (gdouble deg, gfloat m[9])
{
  const gdouble kr = 0.2126, kg = 0.7152, kb = 0.0722;
  const gdouble a = deg * G_PI / 180.0, cs = cos (a), sn = sin (a);
  for (int j = 0; j < 3; j++) {          /* column j = image of unit vector j */
    const gdouble in[3] = { j == 0, j == 1, j == 2 };
    const gdouble y = kr * in[0] + kg * in[1] + kb * in[2];
    const gdouble cb = (in[2] - y) / (2.0 * (1.0 - kb));
    const gdouble cr = (in[0] - y) / (2.0 * (1.0 - kr));
    const gdouble cb2 = cs * cb - sn * cr, cr2 = sn * cb + cs * cr;
    const gdouble r = y + 2.0 * (1.0 - kr) * cr2;
    const gdouble b = y + 2.0 * (1.0 - kb) * cb2;
    const gdouble g = (y - kr * r - kb * b) / kg;
    m[0 * 3 + j] = (gfloat) r;
    m[1 * 3 + j] = (gfloat) g;
    m[2 * 3 + j] = (gfloat) b;
  }
}

/* The step 11b matrix. FALSE = the identity. */
G_GNUC_UNUSED static gboolean
gcc_grade_mix_matrix (const GccGradeParams * p, gfloat m[9])
{
  gboolean changed = FALSE;
  for (int j = 0; j < 3; j++) {
    gdouble keep = 0.0;         /* what the luma loses of channel j */
    if (p->mix_lum > 0.5) {
      keep = gcc_grade_mono_default[j];
      for (int i = 0; i < 3; i++)
        keep -= gcc_grade_mono_default[i] * p->mix[i][j];
      if (p->mix[0][j] == (j == 0) && p->mix[1][j] == (j == 1)
          && p->mix[2][j] == (j == 2))
        keep = 0.0;
    }
    for (int i = 0; i < 3; i++) {
      const gdouble v = p->mix_mono > 0.5 ? p->mono[j] : p->mix[i][j] + keep;
      m[i * 3 + j] = (gfloat) v;
      if (v != (i == j ? 1.0 : 0.0))
        changed = TRUE;
    }
  }
  return changed;
}

/* Lane c of the curve table at y in [0,1]: the GPU's GL_LINEAR lookup at
 * u = (y * 255 + 0.5) / 256. */
G_GNUC_UNUSED static inline gfloat
gcc_grade_curve_lookup (const guint8 * table, int c, gfloat y)
{
  gfloat pos = y * 255.0f;
  int i0 = (int) pos;
  if (i0 >= CURVE_TABLE_SIZE - 1)
    return table[(CURVE_TABLE_SIZE - 1) * 4 + c] / 255.0f;
  if (i0 < 0)
    i0 = 0;
  gfloat f = pos - (gfloat) i0;
  gfloat a = table[i0 * 4 + c], b = table[(i0 + 1) * 4 + c];
  return (a + (b - a) * f) / 255.0f;
}

/* Step 12's luma curve on v (after the channel curves), in place, not
 * clamped. GLSL twin: gcc_grade_lumacurve(). */
G_GNUC_UNUSED static inline void
gcc_grade_luma_curve (const guint8 * table, gfloat v[3])
{
  gfloat l = 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2];
  l = l < 0.0f ? 0.0f : (l > 1.0f ? 1.0f : l);
  const gfloat d = gcc_grade_curve_lookup (table, 3, l) - l;
  v[0] = v[0] + d;
  v[1] = v[1] + d;
  v[2] = v[2] + d;
}

/* The curve table: row 0 = the composed r, g, b curves and the luma curve,
 * row 1 = the master curve alone (in r, g and b), for step 12's lum mix. */
#define GCC_GRADE_TABLE_ROWS 2
#define GCC_GRADE_TABLE_BYTES (CURVE_TABLE_SIZE * 4 * GCC_GRADE_TABLE_ROWS)

/* Step 12 on y (clamped to [0,1]), in place; clamped again unless step 13
 * follows. GLSL twin: gcc_grade_curves(). */
G_GNUC_UNUSED static inline void
gcc_grade_curves (const GccGradeConsts * k, const guint8 * table, gfloat y[3])
{
  gfloat v[3];
  for (int c = 0; c < 3; c++)
    v[c] = gcc_grade_curve_lookup (table, c, y[c]);
  if (k->use_curvelum > 0.5f) {
    const guint8 *m = table + CURVE_TABLE_SIZE * 4;
    gfloat d = (0.2126f * gcc_grade_curve_lookup (m, 0, y[0])
        + 0.7152f * gcc_grade_curve_lookup (m, 1, y[1])
        + 0.0722f * gcc_grade_curve_lookup (m, 2, y[2]))
        - (0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2]);
    d = d * k->lummix;
    v[0] = v[0] + d;
    v[1] = v[1] + d;
    v[2] = v[2] + d;
  }
  if (k->use_luma > 0.5f)
    gcc_grade_luma_curve (table, v);
  for (int c = 0; c < 3; c++)
    y[c] = k->use_clip > 0.5f ? v[c] : CLAMP (v[c], 0.0f, 1.0f);
}

/* `table`: the node's curve table (gcc_grade_build_curve_table ()). */
G_GNUC_UNUSED static void
gcc_grade_derive (const GccGradeParams * p, const guint8 * table,
    GccGradeConsts * k)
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

  /* step 7 only does something where the channels differ from the master */
  {
    gboolean per_channel = t != 0.0 || ti != 0.0;
    for (int c = 1; c < 4; c++)
      if (p->lift[c] != 0.0 || p->gain[c] != 1.0 || p->gamma[c] != 0.0)
        per_channel = TRUE;
    k->use_lummix = (p->lum_mix > 0.0 && per_channel) ? 1.0f : 0.0f;
  }
  k->lummix = (gfloat) (p->lum_mix / 100.0);
  k->offlum = (gfloat) (p->contrast * (0.2126 * p->offset[1]
          + 0.7152 * p->offset[2] + 0.0722 * p->offset[3]));
  k->use_y = p->lum_mix > 0.0 && (p->y_only[0] != 0.0 || p->y_only[1] != 0.0
      || p->y_only[2] != 1.0) ? 1.0f : 0.0f;
  k->ylift = (gfloat) p->y_only[0];
  k->ygain = (gfloat) p->y_only[2];
  k->ypower = (gfloat) pow (2.0, -p->y_only[1]);
  k->mlift = (gfloat) p->lift[0];
  k->mgain = (gfloat) p->gain[0];
  k->mpower = (gfloat) pow (2.0, -p->gamma[0]);
  k->muse_pow = p->gamma[0] != 0.0 ? 1.0f : 0.0f;
  k->moffset = (gfloat) p->offset[0];
  {
    const gdouble lo = MIN (p->log_low, p->log_high), hi = p->log_high;
    const gdouble a = lo - 0.073, width = hi + 0.047 - a;
    k->use_log = 0.0f;
    k->log_lo = (gfloat) lo;
    k->log_up = (gfloat) hi;
    k->log_a = (gfloat) a;
    k->log_iw = (gfloat) (1.0 / width);
    for (int c = 0; c < 3; c++) {
      gdouble s[3];
      for (int i = 0; i < 3; i++) {
        s[i] = p->log_wheel[i][0] + p->log_wheel[i][c + 1];
        if (s[i] != 0.0)
          k->use_log = 1.0f;
      }
      k->log_sh[c] = (gfloat) (s[0] >= 0.0 ? 0.95 * MIN (s[0], 1.0)
          : s[0] / MAX (lo, 0.05));
      /* steepest slope of the band = 2.25 s (hi - lo) / width: below 1 */
      const gdouble m = 0.44 * width;
      k->log_mid[c] = (gfloat) (0.75 * CLAMP (s[1] * (hi - lo), -m, m));
      k->log_hi[c] = (gfloat) (s[2] >= 0.0 ? s[2] / MAX (1.0 - hi, 0.05)
          : 0.99 * MAX (s[2], -1.0));
    }
  }
  k->shadows = (gfloat) (p->shadows / 100.0);
  k->highlights = (gfloat) (p->highlights / 100.0);
  k->use_tonal = (p->shadows != 0.0 || p->highlights != 0.0) ? 1.0f : 0.0f;
  k->use_hue = p->hue != 0.0 ? 1.0f : 0.0f;
  gcc_grade_hue_matrix (p->hue, k->hue);
  k->boost = (gfloat) (p->color_boost / 100.0);
  k->use_boost = p->color_boost != 0.0 ? 1.0f : 0.0f;
  k->use_mix = gcc_grade_mix_matrix (p, k->mix) ? 1.0f : 0.0f;
  if (gcc_grade_has_mid (k)
      || k->use_boost > 0.5f || k->use_mix > 0.5f)
    neutral = FALSE;
  k->use_clip = 0.0f;
  k->use_luma = 0.0f;
  k->use_curvelum = 0.0f;
  for (int i = 0; i < CURVE_TABLE_SIZE; i++) {
    if (table[i * 4 + 3] != i)
      k->use_luma = 1.0f;
    for (int c = 0; c < 3; c++)
      if (p->lum_mix > 0.0
          && table[i * 4 + c] != table[(CURVE_TABLE_SIZE + i) * 4 + c])
        k->use_curvelum = 1.0f;
  }
  /* what the curves make of black and white */
  const gboolean moved = k->use_luma > 0.5f || k->use_curvelum > 0.5f;
  gfloat end0[3] = { 0.0f, 0.0f, 0.0f }, end1[3] = { 1.0f, 1.0f, 1.0f };
  gcc_grade_curves (k, table, end0);
  gcc_grade_curves (k, table, end1);
  for (int c = 0; c < 3; c++) {
    const gdouble t0 = moved ? end0[c] : table[c] / 255.0;
    const gdouble t1 = moved ? end1[c]
        : table[(CURVE_TABLE_SIZE - 1) * 4 + c] / 255.0;
    gdouble lo = (p->clip_low[c + 1] - 50.0) / 100.0;
    gdouble hi = 1.0 + (p->clip_high[c + 1] - 50.0) / 100.0;
    if (p->clip_low[c + 1] != 50.0 || p->clip_high[c + 1] != 50.0
        || p->clip_low_soft[c + 1] != 0.0 || p->clip_high_soft[c + 1] != 0.0)
      k->use_clip = 1.0f;
    if (t1 > t0) {              /* the curve's own ends stay the limits */
      lo = MAX (lo, t0 + MIN (lo, 0.0));
      hi = MIN (hi, t1 + MAX (hi - 1.0, 0.0));
    }
    hi = MAX (hi, lo);
    k->clip_lo[c] = (gfloat) lo;
    k->clip_hi[c] = (gfloat) hi;
    k->clip_wl[c] = (gfloat) (p->clip_low_soft[c + 1] / 200.0 * (hi - lo));
    k->clip_wh[c] = (gfloat) (p->clip_high_soft[c + 1] / 200.0 * (hi - lo));
    k->clip_ext[c] = t1 > t0 ? 1.0f : 0.0f;
  }
  if (k->use_clip > 0.5f)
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

/* Step 7's reference R_c: steps 2-6 with the master values only, no white
 * balance (the same for every channel). GLSL twin: gcc_grade_ref(). */
G_GNUC_UNUSED static gfloat
gcc_grade_ref (const GccGradeConsts * k, gfloat x)
{
  gfloat y = k->mlift + x * (1.0f - k->mlift);
  y = y * k->mgain;
  y = y > 0.0f ? y : 0.0f;
  if (k->muse_pow > 0.5f)
    y = powf (y, k->mpower);
  y = y + k->moffset;
  y = (y - k->pivot) * k->contrast + k->pivot;
  return y;
}

/* Step 7b's K (x). GLSL twin: gcc_grade_knee(). */
G_GNUC_UNUSED static inline gfloat
gcc_grade_knee (gfloat x)
{
  if (x <= -0.06f)
    return 0.0f;
  if (x >= 0.06f)
    return x;
  return (x + 0.06f) * (x + 0.06f) / 0.24f;
}

/* Step 7b for channel c. GLSL twin: gcc_grade_log(). */
G_GNUC_UNUSED static inline gfloat
gcc_grade_log (const GccGradeConsts * k, int c, gfloat y)
{
  gfloat u = (y - k->log_a) * k->log_iw;
  u = u < 0.0f ? 0.0f : (u > 1.0f ? 1.0f : u);
  const gfloat q = 4.0f * u * (1.0f - u);
  return y + k->log_sh[c] * gcc_grade_knee (k->log_lo - y)
      + k->log_mid[c] * (q * sqrtf (q))
      + k->log_hi[c] * gcc_grade_knee (y - k->log_up);
}

/* Steps 7-9 on y (the result of steps 1-6), in place; ref = R (only read
 * when step 7 is on). GLSL twin: gcc_grade_mid(). */
G_GNUC_UNUSED static inline void
gcc_grade_mid (const GccGradeConsts * k, gfloat y[3], const gfloat ref[3])
{
  if (k->use_lummix > 0.5f) {
    gfloat d = (0.2126f * ref[0] + 0.7152f * ref[1] + 0.0722f * ref[2])
        + k->offlum - (0.2126f * y[0] + 0.7152f * y[1] + 0.0722f * y[2]);
    d = d * k->lummix;
    y[0] = y[0] + d;
    y[1] = y[1] + d;
    y[2] = y[2] + d;
  }
  if (k->use_y > 0.5f) {
    const gfloat l = 0.2126f * y[0] + 0.7152f * y[1] + 0.0722f * y[2];
    gfloat n = k->ylift + l * (1.0f - k->ylift);
    n = n * k->ygain;
    if (k->ypower != 1.0f)
      n = powf (MAX (n, 0.0f), k->ypower);
    const gfloat d = (n - l) * k->lummix;
    y[0] = y[0] + d;
    y[1] = y[1] + d;
    y[2] = y[2] + d;
  }
  if (k->use_log > 0.5f)
    for (int c = 0; c < 3; c++)
      y[c] = gcc_grade_log (k, c, y[c]);
  if (k->use_tonal > 0.5f) {
    gfloat l = 0.2126f * y[0] + 0.7152f * y[1] + 0.0722f * y[2];
    l = l < 0.0f ? 0.0f : (l > 1.0f ? 1.0f : l);
    gfloat d;
    if (l < 0.5f) {
      gfloat s = 1.0f - 2.0f * l;
      d = k->shadows * l * (s * s);
    } else {
      gfloat h = 2.0f * l - 1.0f;
      d = k->highlights * (1.0f - l) * (h * h);
    }
    y[0] = y[0] + d;
    y[1] = y[1] + d;
    y[2] = y[2] + d;
  }
  if (k->use_hue > 0.5f) {
    const gfloat *m = k->hue;
    gfloat r = m[0] * y[0] + m[1] * y[1] + m[2] * y[2];
    gfloat g = m[3] * y[0] + m[4] * y[1] + m[5] * y[2];
    gfloat b = m[6] * y[0] + m[7] * y[1] + m[8] * y[2];
    y[0] = r;
    y[1] = g;
    y[2] = b;
  }
}

/* Step 11 on y (after saturation), in place. GLSL twin: gcc_grade_boost(). */
G_GNUC_UNUSED static inline void
gcc_grade_boost (const GccGradeConsts * k, gfloat y[3])
{
  gfloat mx = MAX (MAX (y[0], y[1]), y[2]);
  gfloat mn = MIN (MIN (y[0], y[1]), y[2]);
  gfloat c = mx - mn;
  c = c < 0.0f ? 0.0f : (c > 1.0f ? 1.0f : c);
  gfloat f = 1.0f + k->boost * (k->boost >= 0.0f ? 1.0f - c : c);
  gfloat l = 0.2126f * y[0] + 0.7152f * y[1] + 0.0722f * y[2];
  y[0] = l + (y[0] - l) * f;
  y[1] = l + (y[1] - l) * f;
  y[2] = l + (y[2] - l) * f;
}

/* Step 11b on y, in place. GLSL twin: gcc_grade_mix(). */
G_GNUC_UNUSED static inline void
gcc_grade_mix (const GccGradeConsts * k, gfloat y[3])
{
  const gfloat *m = k->mix;
  const gfloat r = m[0] * y[0] + m[1] * y[1] + m[2] * y[2];
  const gfloat g = m[3] * y[0] + m[4] * y[1] + m[5] * y[2];
  const gfloat b = m[6] * y[0] + m[7] * y[1] + m[8] * y[2];
  y[0] = r;
  y[1] = g;
  y[2] = b;
}

/* Step 13 for channel c: v = the value after the curves, y = before step
 * 12's clamp. GLSL twin: gcc_grade_clip(). */
G_GNUC_UNUSED static inline gfloat
gcc_grade_clip (const GccGradeConsts * k, int c, gfloat v, gfloat y)
{
  const gfloat yc = y < 0.0f ? 0.0f : (y > 1.0f ? 1.0f : y);
  const gfloat wl = k->clip_wl[c], wh = k->clip_wh[c];
  const gfloat kl = k->clip_lo[c] + wl, kh = k->clip_hi[c] - wh;
  v = v + (y - yc) * k->clip_ext[c];
  if (v > kh)
    v = wh > 0.00001f ? k->clip_hi[c] - wh * expf (-(v - kh) / wh)
        : k->clip_hi[c];
  else if (v < kl)
    v = wl > 0.00001f ? k->clip_lo[c] + wl * expf (-(kl - v) / wl)
        : k->clip_lo[c];
  return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

/* GLSL of steps 7-9, 11, 11b and 13 for both GL elements (gccgrade, gccgradegraph):
 * the uniforms they set with gcc_grade_set_uniforms() and the functions
 * gcc_grade_ref / _mid / _boost / _mix / _clip, same float operations
 * and order as the C above. Needs the "contrast" and "pivot" uniforms to be
 * declared before it (both shaders have them). */
#define GCC_GRADE_GLSL \
    "uniform float gp_uselummix;\n" \
    "uniform float gp_lummix;\n" \
    "uniform float gp_offlum;\n" \
    "uniform float gp_usey;\n" \
    "uniform vec3 gp_yonly;\n" \
    "uniform float gp_usecurvelum;\n" \
    "uniform float gp_mlift;\n" \
    "uniform float gp_mgain;\n" \
    "uniform float gp_mpower;\n" \
    "uniform float gp_musepow;\n" \
    "uniform float gp_moffs;\n" \
    "uniform float gp_uselog;\n" \
    "uniform vec3 gp_logsh;\n" \
    "uniform vec3 gp_logmid;\n" \
    "uniform vec3 gp_loghi;\n" \
    "uniform vec4 gp_logrange;\n" \
    "uniform float gp_usetonal;\n" \
    "uniform float gp_shadows;\n" \
    "uniform float gp_highlights;\n" \
    "uniform float gp_usehue;\n" \
    "uniform vec3 gp_hue0;\n" \
    "uniform vec3 gp_hue1;\n" \
    "uniform vec3 gp_hue2;\n" \
    "uniform float gp_useboost;\n" \
    "uniform float gp_boost;\n" \
    "uniform float gp_usemix;\n" \
    "uniform vec3 gp_mix0;\n" \
    "uniform vec3 gp_mix1;\n" \
    "uniform vec3 gp_mix2;\n" \
    "uniform float gp_useluma;\n" \
    "uniform float gp_useclip;\n" \
    "uniform vec3 gp_cliplo;\n" \
    "uniform vec3 gp_cliphi;\n" \
    "uniform vec3 gp_clipwl;\n" \
    "uniform vec3 gp_clipwh;\n" \
    "uniform vec3 gp_clipext;\n" \
    "float gcc_grade_clip1 (float v, float lo, float hi, float wl, float wh)\n" \
    "{\n" \
    "  float kl = lo + wl;\n" \
    "  float kh = hi - wh;\n" \
    "  if (v > kh) {\n" \
    "    v = wh > 0.00001 ? hi - wh * exp (-(v - kh) / wh) : hi;\n" \
    "  } else if (v < kl) {\n" \
    "    v = wl > 0.00001 ? lo + wl * exp (-(kl - v) / wl) : lo;\n" \
    "  }\n" \
    "  return clamp (v, 0.0, 1.0);\n" \
    "}\n" \
    "vec3 gcc_grade_clip (vec3 v, vec3 y)\n" \
    "{\n" \
    "  v = v + (y - clamp (y, 0.0, 1.0)) * gp_clipext;\n" \
    "  return vec3 (\n" \
    "      gcc_grade_clip1 (v.r, gp_cliplo.r, gp_cliphi.r, gp_clipwl.r, gp_clipwh.r),\n" \
    "      gcc_grade_clip1 (v.g, gp_cliplo.g, gp_cliphi.g, gp_clipwl.g, gp_clipwh.g),\n" \
    "      gcc_grade_clip1 (v.b, gp_cliplo.b, gp_cliphi.b, gp_clipwl.b, gp_clipwh.b));\n" \
    "}\n" \
    "float gcc_grade_luma (vec3 c)\n" \
    "{\n" \
    "  return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;\n" \
    "}\n" \
    /* step 12's luma curve: v after the channel curves, the table's 4th */ \
    /* lane at row `row` */ \
    "vec3 gcc_grade_lumacurve (sampler2D t, float row, vec3 v)\n" \
    "{\n" \
    "  float l = clamp (gcc_grade_luma (v), 0.0, 1.0);\n" \
    "  float d = TEX2D (t, vec2 ((l * 255.0 + 0.5) / 256.0, row)).a - l;\n" \
    "  return v + vec3 (d);\n" \
    "}\n" \
    /* the r, g, b lanes of the table at row `row` */ \
    "vec3 gcc_grade_lookup (sampler2D t, float row, vec3 y)\n" \
    "{\n" \
    "  vec3 u = (y * 255.0 + 0.5) / 256.0;\n" \
    "  return vec3 (TEX2D (t, vec2 (u.r, row)).r,\n" \
    "               TEX2D (t, vec2 (u.g, row)).g,\n" \
    "               TEX2D (t, vec2 (u.b, row)).b);\n" \
    "}\n" \
    /* row: the node's curves, mrow: its master curve alone */ \
    "vec3 gcc_grade_curves (sampler2D t, float row, float mrow, vec3 y)\n" \
    "{\n" \
    "  vec3 v = gcc_grade_lookup (t, row, y);\n" \
    "  if (gp_usecurvelum > 0.5) {\n" \
    "    float d = gcc_grade_luma (gcc_grade_lookup (t, mrow, y))\n" \
    "        - gcc_grade_luma (v);\n" \
    "    d = d * gp_lummix;\n" \
    "    v = v + vec3 (d);\n" \
    "  }\n" \
    "  if (gp_useluma > 0.5) v = gcc_grade_lumacurve (t, row, v);\n" \
    "  return gp_useclip > 0.5 ? v : clamp (v, 0.0, 1.0);\n" \
    "}\n" \
    "float gcc_grade_ref (float x)\n" \
    "{\n" \
    "  float y = gp_mlift + x * (1.0 - gp_mlift);\n" \
    "  y = y * gp_mgain;\n" \
    "  y = max (y, 0.0);\n" \
    "  if (gp_musepow > 0.5) y = pow (y, gp_mpower);\n" \
    "  y = y + gp_moffs;\n" \
    "  y = (y - pivot) * contrast + pivot;\n" \
    "  return y;\n" \
    "}\n" \
    "float gcc_grade_knee (float x)\n" \
    "{\n" \
    "  if (x <= -0.06) return 0.0;\n" \
    "  if (x >= 0.06) return x;\n" \
    "  return (x + 0.06) * (x + 0.06) / 0.24;\n" \
    "}\n" \
    /* gp_logrange: low range, high range, midtone start, 1 / width */ \
    "float gcc_grade_log (float y, float sh, float mid, float hi)\n" \
    "{\n" \
    "  float u = clamp ((y - gp_logrange.z) * gp_logrange.w, 0.0, 1.0);\n" \
    "  float q = 4.0 * u * (1.0 - u);\n" \
    "  return y + sh * gcc_grade_knee (gp_logrange.x - y)\n" \
    "      + mid * (q * sqrt (q)) + hi * gcc_grade_knee (y - gp_logrange.y);\n" \
    "}\n" \
    "vec3 gcc_grade_mid (vec3 y, vec3 src)\n" \
    "{\n" \
    "  if (gp_uselummix > 0.5) {\n" \
    "    vec3 r = vec3 (gcc_grade_ref (src.r), gcc_grade_ref (src.g),\n" \
    "                   gcc_grade_ref (src.b));\n" \
    "    float d = gcc_grade_luma (r) + gp_offlum - gcc_grade_luma (y);\n" \
    "    d = d * gp_lummix;\n" \
    "    y = y + vec3 (d);\n" \
    "  }\n" \
    /* gp_yonly: lift, gain, power */ \
    "  if (gp_usey > 0.5) {\n" \
    "    float l = gcc_grade_luma (y);\n" \
    "    float n = gp_yonly.x + l * (1.0 - gp_yonly.x);\n" \
    "    n = n * gp_yonly.y;\n" \
    "    if (gp_yonly.z != 1.0) n = pow (max (n, 0.0), gp_yonly.z);\n" \
    "    y = y + vec3 ((n - l) * gp_lummix);\n" \
    "  }\n" \
    "  if (gp_uselog > 0.5)\n" \
    "    y = vec3 (gcc_grade_log (y.r, gp_logsh.r, gp_logmid.r, gp_loghi.r),\n" \
    "              gcc_grade_log (y.g, gp_logsh.g, gp_logmid.g, gp_loghi.g),\n" \
    "              gcc_grade_log (y.b, gp_logsh.b, gp_logmid.b, gp_loghi.b));\n" \
    "  if (gp_usetonal > 0.5) {\n" \
    "    float l = clamp (gcc_grade_luma (y), 0.0, 1.0);\n" \
    "    float d;\n" \
    "    if (l < 0.5) {\n" \
    "      float s = 1.0 - 2.0 * l;\n" \
    "      d = gp_shadows * l * (s * s);\n" \
    "    } else {\n" \
    "      float h = 2.0 * l - 1.0;\n" \
    "      d = gp_highlights * (1.0 - l) * (h * h);\n" \
    "    }\n" \
    "    y = y + vec3 (d);\n" \
    "  }\n" \
    "  if (gp_usehue > 0.5)\n" \
    "    y = vec3 (dot (gp_hue0, y), dot (gp_hue1, y), dot (gp_hue2, y));\n" \
    "  return y;\n" \
    "}\n" \
    "vec3 gcc_grade_mix (vec3 y)\n" \
    "{\n" \
    "  return vec3 (dot (gp_mix0, y), dot (gp_mix1, y), dot (gp_mix2, y));\n" \
    "}\n" \
    "vec3 gcc_grade_boost (vec3 y)\n" \
    "{\n" \
    "  float mx = max (max (y.r, y.g), y.b);\n" \
    "  float mn = min (min (y.r, y.g), y.b);\n" \
    "  float c = clamp (mx - mn, 0.0, 1.0);\n" \
    "  float f = 1.0 + gp_boost * (gp_boost >= 0.0 ? 1.0 - c : c);\n" \
    "  float l = gcc_grade_luma (y);\n" \
    "  return vec3 (l) + (y - vec3 (l)) * f;\n" \
    "}\n"

#ifdef __GST_GL_SHADER_H__
/* The GCC_GRADE_GLSL uniforms of `k` (shader in use). */
G_GNUC_UNUSED static void
gcc_grade_set_uniforms (GstGLShader * sh, const GccGradeConsts * k)
{
  gst_gl_shader_set_uniform_1f (sh, "gp_uselummix", k->use_lummix);
  gst_gl_shader_set_uniform_1f (sh, "gp_lummix", k->lummix);
  gst_gl_shader_set_uniform_1f (sh, "gp_offlum", k->offlum);
  gst_gl_shader_set_uniform_1f (sh, "gp_usey", k->use_y);
  gst_gl_shader_set_uniform_3f (sh, "gp_yonly", k->ylift, k->ygain, k->ypower);
  gst_gl_shader_set_uniform_1f (sh, "gp_usecurvelum", k->use_curvelum);
  gst_gl_shader_set_uniform_1f (sh, "gp_mlift", k->mlift);
  gst_gl_shader_set_uniform_1f (sh, "gp_mgain", k->mgain);
  gst_gl_shader_set_uniform_1f (sh, "gp_mpower", k->mpower);
  gst_gl_shader_set_uniform_1f (sh, "gp_musepow", k->muse_pow);
  gst_gl_shader_set_uniform_1f (sh, "gp_moffs", k->moffset);
  gst_gl_shader_set_uniform_1f (sh, "gp_uselog", k->use_log);
  gst_gl_shader_set_uniform_3fv (sh, "gp_logsh", 1, k->log_sh);
  gst_gl_shader_set_uniform_3fv (sh, "gp_logmid", 1, k->log_mid);
  gst_gl_shader_set_uniform_3fv (sh, "gp_loghi", 1, k->log_hi);
  gst_gl_shader_set_uniform_4f (sh, "gp_logrange", k->log_lo, k->log_up,
      k->log_a, k->log_iw);
  gst_gl_shader_set_uniform_1f (sh, "gp_usetonal", k->use_tonal);
  gst_gl_shader_set_uniform_1f (sh, "gp_shadows", k->shadows);
  gst_gl_shader_set_uniform_1f (sh, "gp_highlights", k->highlights);
  gst_gl_shader_set_uniform_1f (sh, "gp_usehue", k->use_hue);
  gst_gl_shader_set_uniform_3fv (sh, "gp_hue0", 1, k->hue);
  gst_gl_shader_set_uniform_3fv (sh, "gp_hue1", 1, k->hue + 3);
  gst_gl_shader_set_uniform_3fv (sh, "gp_hue2", 1, k->hue + 6);
  gst_gl_shader_set_uniform_1f (sh, "gp_useboost", k->use_boost);
  gst_gl_shader_set_uniform_1f (sh, "gp_boost", k->boost);
  gst_gl_shader_set_uniform_1f (sh, "gp_usemix", k->use_mix);
  gst_gl_shader_set_uniform_3fv (sh, "gp_mix0", 1, k->mix);
  gst_gl_shader_set_uniform_3fv (sh, "gp_mix1", 1, k->mix + 3);
  gst_gl_shader_set_uniform_3fv (sh, "gp_mix2", 1, k->mix + 6);
  gst_gl_shader_set_uniform_1f (sh, "gp_useluma", k->use_luma);
  gst_gl_shader_set_uniform_1f (sh, "gp_useclip", k->use_clip);
  gst_gl_shader_set_uniform_3fv (sh, "gp_cliplo", 1, k->clip_lo);
  gst_gl_shader_set_uniform_3fv (sh, "gp_cliphi", 1, k->clip_hi);
  gst_gl_shader_set_uniform_3fv (sh, "gp_clipwl", 1, k->clip_wl);
  gst_gl_shader_set_uniform_3fv (sh, "gp_clipwh", 1, k->clip_wh);
  gst_gl_shader_set_uniform_3fv (sh, "gp_clipext", 1, k->clip_ext);
}
#endif

/* The 256-entry composed curve table (gcccurves' build_table()) as RGBA8,
 * the 4th lane being the luma curve, and the master-only row
 * (GCC_GRADE_TABLE_BYTES in all). Returns TRUE when it is the identity (table[i] == i for every
 * channel), i.e. the curves stage can be skipped. */
G_GNUC_UNUSED static gboolean
gcc_grade_build_curve_table (const GccGradeParams * p, guint8 * rgba_out)
{
  gfloat mix[4];
  gfloat t[CURVE_TABLE_SIZE * 3];
  gboolean identity = TRUE;
  for (int c = 0; c < 4; c++)
    mix[c] = (gfloat) (p->curve_intensity[c] / 100.0);
  const gfloat ymix = mix[0] * (gfloat) (p->lum_mix / 100.0);
  const gfloat only[4] = { mix[0], 0.0f, 0.0f, 0.0f };
  build_table_mix (p->curve_points, only, t);
  for (int i = 0; i < CURVE_TABLE_SIZE; i++) {
    guint8 *o = rgba_out + (CURVE_TABLE_SIZE + i) * 4;
    for (int c = 0; c < 3; c++)
      o[c] = (guint8) floorf (CLAMP (t[i * 3 + c], 0.0f, 1.0f) * 255.0f + 0.5f);
    o[3] = 255;
  }
  build_table_mix (p->curve_points, mix, t);
  Curve1D luma;
  parse_curve_luma (p->curve_points, &luma);
  for (int i = 0; i < CURVE_TABLE_SIZE; i++) {
    for (int c = 0; c < 3; c++) {
      gfloat v = t[i * 3 + c];
      v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
      guint8 b = (guint8) floorf (v * 255.0f + 0.5f);
      rgba_out[i * 4 + c] = b;
      if (b != i)
        identity = FALSE;
    }
    {
      const gfloat x = (gfloat) i / (gfloat) (CURVE_TABLE_SIZE - 1);
      const gfloat v = CLAMP (curve_mix (x, pchip_eval (luma.x, luma.y, luma.n,
                  x), ymix), 0.0f, 1.0f);
      const guint8 b = (guint8) floorf (v * 255.0f + 0.5f);
      rgba_out[i * 4 + 3] = b;
      if (b != i)
        identity = FALSE;
    }
  }
  return identity;
}

#endif
