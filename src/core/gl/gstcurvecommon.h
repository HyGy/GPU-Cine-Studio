/* GPU Cine Studio - shared tonal-curve code ("curve-points" format,
 * monotone cubic Hermite spline, 256-entry table).
 *
 * Used by gcccurves (gstglcurves.c) and by the colour-grade node elements
 * gccgrade (gstglgrade.c, GPU) and gcsgrade (gstcsgrade.c, CPU), so the
 * Curves effect and a grade node's curves can never parse or interpolate a
 * curve differently. Header-only (static functions): each element is a
 * self-contained C file, and the test harnesses compile them directly.
 */
#ifndef __GST_CURVE_COMMON_H__
#define __GST_CURVE_COMMON_H__

#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define CURVE_TABLE_SIZE 256
/* Hard ceiling on control points per channel - generous (the old
 * frei0r-based plan capped at 5; this is just a sanity bound against a
 * malformed/huge property string, not a UX-visible limit). */
#define CURVE_MAX_POINTS 64

/* ------------------------------------------------------------------ */
/* monotone cubic Hermite interpolation (Fritsch-Carlson)             */
/* ------------------------------------------------------------------ */

typedef struct
{
  gfloat x[CURVE_MAX_POINTS];
  gfloat y[CURVE_MAX_POINTS];
  gint n;
} Curve1D;

G_GNUC_UNUSED static void
curve1d_identity (Curve1D * c)
{
  c->n = 2;
  c->x[0] = 0.0f; c->y[0] = 0.0f;
  c->x[1] = 1.0f; c->y[1] = 1.0f;
}

/* Evaluates a monotone cubic Hermite spline through (xs,ys) (xs strictly
 * increasing, n>=2) at x, clamping x into [xs[0], xs[n-1]] first (curve
 * points are expected to span the full [0,1] domain via pinned
 * endpoints - see the QML editor - so this clamp is a defensive
 * fallback, not the normal path). Tangents use the Fritsch-Carlson
 * (1980) limiter, which provably never overshoots a monotone data
 * segment - plain Catmull-Rom can, which would locally invert contrast
 * on a tone curve. */
G_GNUC_UNUSED static gfloat
pchip_eval (const gfloat * xs, const gfloat * ys, gint n, gfloat x)
{
  gfloat h[CURVE_MAX_POINTS - 1], d[CURVE_MAX_POINTS - 1];
  gfloat m[CURVE_MAX_POINTS];
  gint k, seg;

  if (n < 2)
    return CLAMP (x, 0.0f, 1.0f);
  if (n > CURVE_MAX_POINTS)
    n = CURVE_MAX_POINTS;

  x = CLAMP (x, xs[0], xs[n - 1]);

  if (n == 2)
    return ys[0] + (ys[1] - ys[0]) * ((x - xs[0]) / (xs[1] - xs[0]));

  for (k = 0; k < n - 1; k++) {
    h[k] = xs[k + 1] - xs[k];
    d[k] = (h[k] > 1e-6f) ? (ys[k + 1] - ys[k]) / h[k] : 0.0f;
  }

  /* Endpoint tangents: one-sided 3-point estimate, monotonicity-limited
   * to never exceed (or reverse the sign of) the adjacent secant. */
  m[0] = d[0];
  m[n - 1] = d[n - 2];
  if (n > 2) {
    gfloat m0 = ((2.0f * h[0] + h[1]) * d[0] - h[0] * d[1]) / (h[0] + h[1]);
    if ((m0 > 0) != (d[0] > 0))
      m0 = 0.0f;
    else if ((d[0] > 0) != (d[1] > 0) && fabsf (m0) > 3.0f * fabsf (d[0]))
      m0 = 3.0f * d[0];
    m[0] = m0;

    gfloat mn = ((2.0f * h[n - 2] + h[n - 3]) * d[n - 2]
        - h[n - 2] * d[n - 3]) / (h[n - 2] + h[n - 3]);
    if ((mn > 0) != (d[n - 2] > 0))
      mn = 0.0f;
    else if ((d[n - 2] > 0) != (d[n - 3] > 0) &&
        fabsf (mn) > 3.0f * fabsf (d[n - 2]))
      mn = 3.0f * d[n - 2];
    m[n - 1] = mn;
  }

  /* Interior tangents: zero at a local extremum (sign change in the
   * secants), else a weighted harmonic mean of the two adjacent
   * secants, limited so the Hermite segment on neither side overshoots. */
  for (k = 1; k < n - 1; k++) {
    if (d[k - 1] == 0.0f || d[k] == 0.0f || (d[k - 1] > 0) != (d[k] > 0)) {
      m[k] = 0.0f;
      continue;
    }
    gfloat w1 = 2.0f * h[k] + h[k - 1];
    gfloat w2 = h[k] + 2.0f * h[k - 1];
    m[k] = (w1 + w2) / (w1 / d[k - 1] + w2 / d[k]);
  }
  for (k = 0; k < n - 1; k++) {
    if (d[k] == 0.0f) {
      m[k] = 0.0f;
      m[k + 1] = 0.0f;
      continue;
    }
    gfloat alpha = m[k] / d[k];
    gfloat beta = m[k + 1] / d[k];
    gfloat sq = alpha * alpha + beta * beta;
    if (sq > 9.0f) {
      gfloat tau = 3.0f / sqrtf (sq);
      m[k] = tau * alpha * d[k];
      m[k + 1] = tau * beta * d[k];
    }
  }

  seg = n - 2;
  for (k = 0; k < n - 1; k++) {
    if (x <= xs[k + 1]) {
      seg = k;
      break;
    }
  }
  {
    gfloat t = (x - xs[seg]) / h[seg];
    gfloat t2 = t * t, t3 = t2 * t;
    gfloat h00 = 2 * t3 - 3 * t2 + 1;
    gfloat h10 = t3 - 2 * t2 + t;
    gfloat h01 = -2 * t3 + 3 * t2;
    gfloat h11 = t3 - t2;
    return h00 * ys[seg] + h10 * h[seg] * m[seg]
        + h01 * ys[seg + 1] + h11 * h[seg] * m[seg + 1];
  }
}

/* ------------------------------------------------------------------ */
/* "curve-points" string parsing                                      */
/* ------------------------------------------------------------------ */

/* Format: up to 4 channel specs separated by '|', each
 * "<letter>:<in>,<out>;<in>,<out>;...". Letter is one of m/r/g/b
 * (master/red/green/blue); an omitted channel stays identity. Example:
 * "m:0,0;1,1|r:0,0;0.25,0.18;1,1|g:0,0;1,1|b:0,0;1,1"
 * Points need not arrive pre-sorted; this parser sorts by input value
 * and drops a point whose input duplicates the previous one (ties would
 * make the spline's secant slope undefined). A channel that parses to
 * fewer than 2 usable points, or is absent, falls back to identity -
 * never a black/garbage curve from a malformed string. */
G_GNUC_UNUSED static void
parse_channel_points (const gchar * spec, Curve1D * out)
{
  gfloat xs[CURVE_MAX_POINTS], ys[CURVE_MAX_POINTS];
  gint n = 0;
  gchar **points = g_strsplit (spec, ";", -1);

  for (gint i = 0; points[i] != NULL && n < CURVE_MAX_POINTS; i++) {
    gfloat in, outv;
    if (sscanf (points[i], "%f,%f", &in, &outv) == 2) {
      xs[n] = CLAMP (in, 0.0f, 1.0f);
      ys[n] = CLAMP (outv, 0.0f, 1.0f);
      n++;
    }
  }
  g_strfreev (points);

  /* insertion sort by x (n is tiny) */
  for (gint i = 1; i < n; i++) {
    gfloat kx = xs[i], ky = ys[i];
    gint j = i - 1;
    while (j >= 0 && xs[j] > kx) {
      xs[j + 1] = xs[j]; ys[j + 1] = ys[j];
      j--;
    }
    xs[j + 1] = kx; ys[j + 1] = ky;
  }
  /* drop duplicate-x points (keep the first) */
  gint w = 0;
  for (gint i = 0; i < n; i++) {
    if (w > 0 && xs[i] - xs[w - 1] < 1e-6f)
      continue;
    xs[w] = xs[i]; ys[w] = ys[i];
    w++;
  }
  n = w;

  if (n < 2) {
    curve1d_identity (out);
    return;
  }
  out->n = n;
  memcpy (out->x, xs, n * sizeof (gfloat));
  memcpy (out->y, ys, n * sizeof (gfloat));
}

G_GNUC_UNUSED static void
parse_curve_points (const gchar * spec, Curve1D * m, Curve1D * r,
    Curve1D * g, Curve1D * b)
{
  curve1d_identity (m);
  curve1d_identity (r);
  curve1d_identity (g);
  curve1d_identity (b);
  if (!spec || !*spec)
    return;

  gchar **channels = g_strsplit (spec, "|", -1);
  for (gint i = 0; channels[i] != NULL; i++) {
    gchar *ch = channels[i];
    if (strlen (ch) < 2 || ch[1] != ':')
      continue;
    switch (ch[0]) {
      case 'm': parse_channel_points (ch + 2, m); break;
      case 'r': parse_channel_points (ch + 2, r); break;
      case 'g': parse_channel_points (ch + 2, g); break;
      case 'b': parse_channel_points (ch + 2, b); break;
      default: break;
    }
  }
  g_strfreev (channels);
}

/* The grade node's luma-only curve: section "y:" of the same string (the
 * Curves effect ignores it). Identity when there is none. */
G_GNUC_UNUSED static void
parse_curve_luma (const gchar * spec, Curve1D * y)
{
  curve1d_identity (y);
  if (!spec || !*spec)
    return;
  gchar **channels = g_strsplit (spec, "|", -1);
  for (gint i = 0; channels[i] != NULL; i++)
    if (channels[i][0] == 'y' && channels[i][1] == ':')
      parse_channel_points (channels[i] + 2, y);
  g_strfreev (channels);
}

/* Builds the composed 256x3 table: per Photoshop's own semantics, the
 * master (RGB-combined) curve is applied ON TOP OF each already
 * per-channel-curved value, not independently of it.
 * mix (NULL = all 1): how much of each curve is used, m r g b, 0..1 -
 * out = in + (curve (in) - in) * mix, per curve. */
G_GNUC_UNUSED static inline gfloat
curve_mix (gfloat in, gfloat out, gfloat mix)
{
  return mix == 1.0f ? out : in + (out - in) * mix;
}

G_GNUC_UNUSED static void
build_table_mix (const gchar * spec, const gfloat * mix, gfloat * table_out)
{
  static const gfloat full[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
  const gfloat *k = mix ? mix : full;
  Curve1D m, r, g, b;
  parse_curve_points (spec, &m, &r, &g, &b);

  for (gint i = 0; i < CURVE_TABLE_SIZE; i++) {
    gfloat x = (gfloat) i / (gfloat) (CURVE_TABLE_SIZE - 1);
    gfloat rv = curve_mix (x, pchip_eval (r.x, r.y, r.n, x), k[1]);
    gfloat gv = curve_mix (x, pchip_eval (g.x, g.y, g.n, x), k[2]);
    gfloat bv = curve_mix (x, pchip_eval (b.x, b.y, b.n, x), k[3]);
    rv = curve_mix (rv, pchip_eval (m.x, m.y, m.n, rv), k[0]);
    gv = curve_mix (gv, pchip_eval (m.x, m.y, m.n, gv), k[0]);
    bv = curve_mix (bv, pchip_eval (m.x, m.y, m.n, bv), k[0]);
    table_out[i * 3 + 0] = CLAMP (rv, 0.0f, 1.0f);
    table_out[i * 3 + 1] = CLAMP (gv, 0.0f, 1.0f);
    table_out[i * 3 + 2] = CLAMP (bv, 0.0f, 1.0f);
  }
}

G_GNUC_UNUSED static void
build_table (const gchar * spec, gfloat * table_out)
{
  build_table_mix (spec, NULL, table_out);
}

#endif
