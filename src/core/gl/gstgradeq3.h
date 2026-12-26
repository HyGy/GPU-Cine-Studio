/* The 3D qualifier's key (Colour tab, Qualifier > 3D): lines drawn over the
 * picture leave colour samples, a pixel is selected by how near it is to them in
 * Y'UV (BT.709). Plain C for the engines (gstgradegraphcommon.h) and the picker
 * (ColourMatte.cpp); the GLSL twin is gg_mq3 () in gstglgradegraph.c - same
 * operations, same order.
 *
 * A sample selects  chroma part x brightness part:
 *   flat (default): 1 up to the tolerance, then falls to 0 over the softness
 *   soft:           a smooth fall from the sample itself to tolerance + softness
 *   tight:          a quarter of the tolerance, no softness at all
 *   luma:           only the brightness part
 * The key is the largest of the added samples; where a subtracted one reaches as
 * well, the nearer of the two wins (the subtracted one when they are as near), with
 * a soft border on the added side.
 * X / Y / angle move and turn the samples in the UV plane; adaptive softness: a
 * greyish sample gets less of it, so that it does not reach every hue at once.
 */
#ifndef __GST_GRADE_Q3_H__
#define __GST_GRADE_Q3_H__

#include <math.h>

#define GCC_Q3_MAX 128

typedef struct
{
  int n;
  int added;                    /* samples that select */
  int mode;                     /* 0 flat, 1 soft, 2 tight, 3 luma */
  float tol;                    /* chroma tolerance (UV distance) */
  float lo, hi, ls, hs;         /* brightness: below, above, their softness */
  float s[GCC_Q3_MAX][4];       /* y, u, v, chroma softness (+ 2: subtracts) */
} GccQ3;

/* All values on the palette's scales: tol, soft, low, high, lsoft, hsoft 0..100 */
static inline void
gcc_q3_begin (GccQ3 * q, int mode, double tol, double low, double high,
    double lsoft, double hsoft)
{
  const double k = mode == 2 ? 0.25 : 1.0;
  q->n = q->added = 0;
  q->mode = mode;
  q->tol = (float) (tol / 100.0 * 0.25 * k);
  q->lo = (float) (low / 100.0 * k);
  q->hi = (float) (high / 100.0 * k);
  q->ls = mode == 2 ? 0.0f : (float) (lsoft / 100.0);
  q->hs = mode == 2 ? 0.0f : (float) (hsoft / 100.0);
}

/* x, y -100..100, angle in degrees; 0: there is no room for another sample */
static inline int
gcc_q3_add (GccQ3 * q, const double *rgb, int sub, double soft, int adaptive,
    double x, double y, double angle)
{
  const double l = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
  const double u = (rgb[2] - l) / 1.8556, v = (rgb[0] - l) / 1.5748;
  const double a = angle * 3.14159265358979323846 / 180.0;
  double w = q->mode >= 2 ? 0.0 : soft / 100.0 * 0.5;
  float *s;
  if (q->n >= GCC_Q3_MAX)
    return 0;
  if (adaptive) {
    double c = sqrt (u * u + v * v) / 0.2;
    w *= c < 0.25 ? 0.25 : c > 1.0 ? 1.0 : c;
  }
  s = q->s[q->n++];
  s[0] = (float) l;
  s[1] = (float) (u * cos (a) - v * sin (a) + x / 100.0 * 0.25);
  s[2] = (float) (u * sin (a) + v * cos (a) + y / 100.0 * 0.25);
  s[3] = (float) (w + (sub ? 2.0 : 0.0));
  if (!sub)
    q->added++;
  return 1;
}

static inline float
gcc_q3_at (const GccQ3 * q, const float *c)
{
  const float y = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
  const float u = (c[2] - y) / 1.8556f, v = (c[0] - y) / 1.5748f;
  float ka = 0.0f, ks = 0.0f, da = 1e9f, ds = 1e9f;
  for (int i = 0; i < q->n; i++) {
    const float *s = q->s[i];
    const float dy = y - s[0];
    const float over = dy < 0.0f ? -dy - q->lo : dy - q->hi;
    const float ysoft = dy < 0.0f ? q->ls : q->hs;
    float w = over <= 0.0f ? 1.0f : ysoft > 0.0f ? 1.0f - over / ysoft : 0.0f;
    float du, dv, dc = 0.0f, d;
    if (w <= 0.0f)
      continue;
    if (q->mode != 3) {
      const int sub = s[3] > 1.5f;
      const float soft = sub ? s[3] - 2.0f : s[3];
      float k;
      du = u - s[1];
      dv = v - s[2];
      dc = sqrtf (du * du + dv * dv);
      if (q->mode == 1) {
        k = 1.0f - dc / (q->tol + soft + 1e-6f);
        k = k <= 0.0f ? 0.0f : k * k * (3.0f - 2.0f * k);
      } else {
        k = dc <= q->tol ? 1.0f : soft > 1e-6f ? 1.0f - (dc - q->tol) / soft
            : 0.0f;
      }
      if (k <= 0.0f)
        continue;
      w *= k;
    }
    d = sqrtf (dc * dc + 0.25f * dy * dy);
    if (s[3] > 1.5f) {
      ks = w > ks ? w : ks;
      ds = d < ds ? d : ds;
    } else {
      ka = w > ka ? w : ka;
      da = d < da ? d : da;
    }
  }
  if (ka > 0.0f && ks > 0.0f) {
    float r = (da / (da + ds + 1e-6f) - 0.25f) / 0.25f;
    r = r < 0.0f ? 0.0f : r > 1.0f ? 1.0f : r;
    ka *= 1.0f - ks * r;
  }
  return ka;
}

#endif
