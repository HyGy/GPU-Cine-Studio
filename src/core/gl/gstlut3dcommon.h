/* GPU Cine Studio - shared 3D LUT (.cube) code.
 *
 * Used by gcclut3d (gstgllut3d.c, GPU) and by the colour-grade graph
 * elements gccgradegraph (gstglgradegraph.c, GPU) / gcsgradegraph
 * (gstcsgradegraph.c, CPU), so a "lut3d" effect and a grade's LUT node can
 * never parse a .cube file differently. Header-only (static functions):
 * each element is a self-contained C file and the test harnesses compile
 * them directly.
 *
 * The lookup (both GPU elements and the CPU twin):
 *   n   = clamp ((x - DOMAIN_MIN) / (DOMAIN_MAX - DOMAIN_MIN), 0, 1)
 *   pos = n * (N - 1)                  (per channel, grid units)
 *   graded = trilinear interpolation of the N^3 grid at pos
 *   out = mix (x, graded, intensity)   (= x + (graded - x) * intensity)
 * On the GPU the trilinear interpolation is the GL_LINEAR filtering of a
 * GL_TEXTURE_3D sampled at (pos + 0.5) / N (texel centres - see gstgllut3d.c
 * for why the half-texel scale matters); gcc_lut3d_sample() below is the same
 * interpolation in float on the CPU.
 */
#ifndef __GST_LUT3D_COMMON_H__
#define __GST_LUT3D_COMMON_H__

#include <glib.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Adobe Cube LUT Specification 1.0:
 *   - ASCII, one directive/triple per line
 *   - '#' starts a comment; blank lines ignored
 *   - TITLE "..."                   (ignored here)
 *   - LUT_3D_SIZE N                 (2..256; we accept 2..256)
 *   - LUT_1D_SIZE N                 (1D LUTs: rejected, not our job)
 *   - DOMAIN_MIN r g b              (default 0 0 0)
 *   - DOMAIN_MAX r g b              (default 1 1 1)
 *   - then exactly N*N*N lines of "r g b" floats, with RED varying
 *     fastest and BLUE slowest -- which is exactly GL_TEXTURE_3D's
 *     own memory order for width=R, height=G, depth=B, so the parsed
 *     array uploads with no reshuffling.
 * Values may exceed [0,1] (HDR/log LUTs); we do not clamp on parse.
 */
G_GNUC_UNUSED static gboolean
gcc_lut3d_parse_cube (const gchar * path, gfloat ** out_data,
    gint * out_size, gfloat out_dmin[3], gfloat out_dmax[3], GError ** error)
{
  FILE *f = fopen (path, "rb");
  gchar line[1024];
  gint size = -1;
  gfloat *data = NULL;
  gint64 n_entries = 0, got = 0;

  out_dmin[0] = out_dmin[1] = out_dmin[2] = 0.0f;
  out_dmax[0] = out_dmax[1] = out_dmax[2] = 1.0f;

  if (!f) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
        "cannot open LUT file '%s'", path);
    return FALSE;
  }

  while (fgets (line, sizeof (line), f)) {
    gchar *p = line;
    gchar *hash;
    gfloat a, b, c;

    hash = strchr (p, '#');
    if (hash)
      *hash = '\0';
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
      p++;
    if (*p == '\0')
      continue;

    if (g_ascii_strncasecmp (p, "TITLE", 5) == 0)
      continue;
    if (g_ascii_strncasecmp (p, "LUT_1D_SIZE", 11) == 0) {
      g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
          "'%s' is a 1D LUT; gcclut3d requires a 3D (LUT_3D_SIZE) cube", path);
      goto fail;
    }
    if (g_ascii_strncasecmp (p, "LUT_3D_SIZE", 11) == 0) {
      if (sscanf (p + 11, "%d", &size) != 1 || size < 2 || size > 256) {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
            "invalid LUT_3D_SIZE in '%s'", path);
        goto fail;
      }
      n_entries = (gint64) size * size * size;
      g_free (data);
      data = g_new (gfloat, n_entries * 3);
      continue;
    }
    if (g_ascii_strncasecmp (p, "DOMAIN_MIN", 10) == 0) {
      if (sscanf (p + 10, "%f %f %f", &a, &b, &c) == 3) {
        out_dmin[0] = a; out_dmin[1] = b; out_dmin[2] = c;
      }
      continue;
    }
    if (g_ascii_strncasecmp (p, "DOMAIN_MAX", 10) == 0) {
      if (sscanf (p + 10, "%f %f %f", &a, &b, &c) == 3) {
        out_dmax[0] = a; out_dmax[1] = b; out_dmax[2] = c;
      }
      continue;
    }

    /* data triple */
    if (sscanf (p, "%f %f %f", &a, &b, &c) == 3) {
      if (!data) {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
            "'%s' has LUT data before any LUT_3D_SIZE header", path);
        goto fail;
      }
      if (got >= n_entries) {
        got++;                  /* count the overflow, reported below */
        continue;
      }
      data[got * 3 + 0] = a;
      data[got * 3 + 1] = b;
      data[got * 3 + 2] = c;
      got++;
      continue;
    }
    /* unknown directive: ignore (forward compatible) */
  }
  fclose (f);
  f = NULL;

  if (size < 0) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
        "'%s' has no LUT_3D_SIZE header", path);
    goto fail;
  }
  if (got != n_entries) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
        "'%s' declares LUT_3D_SIZE %d (%" G_GINT64_FORMAT " entries) but has %"
        G_GINT64_FORMAT, path, size, n_entries, got);
    goto fail;
  }
  for (gint i = 0; i < 3; i++) {
    if (!(out_dmax[i] > out_dmin[i])) {
      g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
          "'%s' has a degenerate DOMAIN_MIN/DOMAIN_MAX on channel %d", path, i);
      goto fail;
    }
  }

  *out_data = data;
  *out_size = size;
  return TRUE;

fail:
  if (f)
    fclose (f);
  g_free (data);
  return FALSE;
}

/* ------------------------------------------------------------------ */
/* Shared, reference-counted parsed LUTs (process-wide cache)          */
/* ------------------------------------------------------------------ */

/* One parsed .cube file. Immutable once created; shared between every
 * element instance (preview and export pipelines, every clip) that uses the
 * same file, so a graph property change (a slider drag on another node)
 * never re-reads the file. Keyed by path + mtime + size: an edited file is
 * re-read on the next graph change. */
typedef struct
{
  gint refcount;
  gchar *key;
  gfloat *data;                 /* size^3 * 3 floats, R fastest */
  gint size;
  gfloat dmin[3], dmax[3];
} GccLut3D;

G_GNUC_UNUSED static GMutex gcc_lut3d_cache_lock;
G_GNUC_UNUSED static GHashTable *gcc_lut3d_cache;     /* key -> GccLut3D* (borrowed) */

G_GNUC_UNUSED static GccLut3D *
gcc_lut3d_ref (GccLut3D * l)
{
  if (l)
    g_atomic_int_inc (&l->refcount);
  return l;
}

G_GNUC_UNUSED static void
gcc_lut3d_unref (GccLut3D * l)
{
  if (!l)
    return;
  g_mutex_lock (&gcc_lut3d_cache_lock);
  if (g_atomic_int_dec_and_test (&l->refcount)) {
    if (gcc_lut3d_cache && g_hash_table_lookup (gcc_lut3d_cache, l->key) == l)
      g_hash_table_remove (gcc_lut3d_cache, l->key);
    g_free (l->key);
    g_free (l->data);
    g_free (l);
  }
  g_mutex_unlock (&gcc_lut3d_cache_lock);
}

/* The parsed LUT of `path` (a new reference) or NULL with *error set. */
G_GNUC_UNUSED static GccLut3D *
gcc_lut3d_get (const gchar * path, GError ** error)
{
  GStatBuf st;
  gchar *key;
  GccLut3D *l;

  if (!path || !*path) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "no LUT file");
    return NULL;
  }
  if (g_stat (path, &st) != 0) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
        "cannot open LUT file '%s'", path);
    return NULL;
  }
  key = g_strdup_printf ("%s|%" G_GINT64_FORMAT "|%" G_GINT64_FORMAT, path,
      (gint64) st.st_mtime, (gint64) st.st_size);

  g_mutex_lock (&gcc_lut3d_cache_lock);
  if (!gcc_lut3d_cache)
    gcc_lut3d_cache = g_hash_table_new (g_str_hash, g_str_equal);
  l = g_hash_table_lookup (gcc_lut3d_cache, key);
  if (l) {
    g_atomic_int_inc (&l->refcount);
    g_mutex_unlock (&gcc_lut3d_cache_lock);
    g_free (key);
    return l;
  }
  g_mutex_unlock (&gcc_lut3d_cache_lock);

  l = g_new0 (GccLut3D, 1);
  if (!gcc_lut3d_parse_cube (path, &l->data, &l->size, l->dmin, l->dmax,
          error)) {
    g_free (l);
    g_free (key);
    return NULL;
  }
  l->refcount = 1;
  l->key = key;

  g_mutex_lock (&gcc_lut3d_cache_lock);
  {
    GccLut3D *other = g_hash_table_lookup (gcc_lut3d_cache, key);
    if (other) {                /* parsed twice concurrently: keep the first */
      g_atomic_int_inc (&other->refcount);
      g_mutex_unlock (&gcc_lut3d_cache_lock);
      g_free (l->data);
      g_free (l->key);
      g_free (l);
      return other;
    }
    g_hash_table_insert (gcc_lut3d_cache, l->key, l);
  }
  g_mutex_unlock (&gcc_lut3d_cache_lock);
  return l;
}

/* CPU lookup of one RGB value (non-linear R'G'B', any range): the graded
 * colour BEFORE the intensity mix, i.e. what the GPU's GL_LINEAR 3D texture
 * fetch returns. */
G_GNUC_UNUSED static void
gcc_lut3d_sample (const GccLut3D * l, const gfloat in[3], gfloat out[3])
{
  const gint N = l->size;
  gint i0[3], i1[3];
  gfloat f[3];

  for (int c = 0; c < 3; c++) {
    gfloat n = (in[c] - l->dmin[c]) / (l->dmax[c] - l->dmin[c]);
    n = n < 0.0f ? 0.0f : (n > 1.0f ? 1.0f : n);
    gfloat pos = n * (gfloat) (N - 1);
    gint i = (gint) pos;
    if (i > N - 2)
      i = N - 2;
    i0[c] = i;
    i1[c] = i + 1;
    f[c] = pos - (gfloat) i;
  }
#define LUTV(r, g, b, ch) l->data[((((gsize) (b) * N) + (g)) * N + (r)) * 3 + (ch)]
  for (int ch = 0; ch < 3; ch++) {
    gfloat c000 = LUTV (i0[0], i0[1], i0[2], ch);
    gfloat c100 = LUTV (i1[0], i0[1], i0[2], ch);
    gfloat c010 = LUTV (i0[0], i1[1], i0[2], ch);
    gfloat c110 = LUTV (i1[0], i1[1], i0[2], ch);
    gfloat c001 = LUTV (i0[0], i0[1], i1[2], ch);
    gfloat c101 = LUTV (i1[0], i0[1], i1[2], ch);
    gfloat c011 = LUTV (i0[0], i1[1], i1[2], ch);
    gfloat c111 = LUTV (i1[0], i1[1], i1[2], ch);
    gfloat c00 = c000 + (c100 - c000) * f[0];
    gfloat c10 = c010 + (c110 - c010) * f[0];
    gfloat c01 = c001 + (c101 - c001) * f[0];
    gfloat c11 = c011 + (c111 - c011) * f[0];
    gfloat c0 = c00 + (c10 - c00) * f[1];
    gfloat c1 = c01 + (c11 - c01) * f[1];
    out[ch] = c0 + (c1 - c0) * f[2];
  }
#undef LUTV
}

#endif
