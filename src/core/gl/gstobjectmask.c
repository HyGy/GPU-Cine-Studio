#include "gstobjectmask.h"

#include <gio/gio.h>
#include <math.h>
#include <string.h>

G_STATIC_ASSERT (sizeof (GccObjHead) == 24);
G_STATIC_ASSERT (sizeof (GccObjEntry) == 64);

struct _GccObjFile
{
  gint ref;                     /* under files_lock */
  gchar *path;
  GMappedFile *map;
  GccObjHead head;
  GccObjEntry *entries;
};

static GMutex files_lock;
static GHashTable *files;       /* path -> GccObjFile, not a reference */

static gboolean
bad_file (GError ** error, const gchar * path)
{
  g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
      "the object mask '%s' is damaged", path);
  return FALSE;
}

/* Everything in it is checked: a project may come from somewhere else. */
static gboolean
obj_file_read (GccObjFile * f, GError ** error)
{
  const gsize size = g_mapped_file_get_length (f->map);
  const gchar *d = g_mapped_file_get_contents (f->map);
  gsize at = 8 + sizeof (GccObjHead);

  if (G_BYTE_ORDER != G_LITTLE_ENDIAN || size < at || memcmp (d, GCC_OBJ_MAGIC,
          8) != 0)
    return bad_file (error, f->path);
  memcpy (&f->head, d + 8, sizeof (GccObjHead));
  if (f->head.count < 1 || f->head.count > (size - at) / sizeof (GccObjEntry)
      || f->head.width < 1 || f->head.height < 1 || f->head.width > 65536
      || f->head.height > 65536 || f->head.gap < 1)
    return bad_file (error, f->path);
  f->entries = g_new (GccObjEntry, f->head.count);
  memcpy (f->entries, d + at, sizeof (GccObjEntry) * f->head.count);
  at += sizeof (GccObjEntry) * f->head.count;
  if (f->head.name_len > size - at)
    return bad_file (error, f->path);
  for (guint i = 0; i < f->head.count; i++) {
    const GccObjEntry *e = &f->entries[i];
    if (e->mw < 1 || e->mh < 1 || e->mw > GCC_OBJ_MAX_SIDE
        || e->mh > GCC_OBJ_MAX_SIDE || !(e->w > 0) || !(e->h > 0)
        || !isfinite (e->x + e->y + e->w + e->h) || e->off > size
        || e->len > size - e->off || (i > 0 && e->us <= f->entries[i - 1].us))
      return bad_file (error, f->path);
  }
  return TRUE;
}

static void
obj_file_free (GccObjFile * f)
{
  if (f->map)
    g_mapped_file_unref (f->map);
  g_free (f->entries);
  g_free (f->path);
  g_free (f);
}

GccObjFile *
gcc_obj_file_get (const gchar * path, GError ** error)
{
  GccObjFile *f;

  g_mutex_lock (&files_lock);
  if (!files)
    files = g_hash_table_new (g_str_hash, g_str_equal);
  f = g_hash_table_lookup (files, path);
  if (f) {
    f->ref++;
  } else {
    f = g_new0 (GccObjFile, 1);
    f->ref = 1;
    f->path = g_strdup (path);
    f->map = g_mapped_file_new (path, FALSE, error);
    if (!f->map || !obj_file_read (f, error))
      g_clear_pointer (&f, obj_file_free);
    else
      g_hash_table_insert (files, f->path, f);
  }
  g_mutex_unlock (&files_lock);
  return f;
}

GccObjFile *
gcc_obj_file_ref (GccObjFile * f)
{
  g_mutex_lock (&files_lock);
  f->ref++;
  g_mutex_unlock (&files_lock);
  return f;
}

void
gcc_obj_file_unref (GccObjFile * f)
{
  if (!f)
    return;
  g_mutex_lock (&files_lock);
  if (--f->ref == 0) {
    g_hash_table_remove (files, f->path);
    obj_file_free (f);
  }
  g_mutex_unlock (&files_lock);
}

const GccObjHead *
gcc_obj_file_head (const GccObjFile * f)
{
  return &f->head;
}

const GccObjEntry *
gcc_obj_file_entry (const GccObjFile * f, guint i)
{
  return &f->entries[i];
}

gchar *
gcc_obj_file_name (const GccObjFile * f)
{
  return g_strndup (g_mapped_file_get_contents (f->map) + 8 +
      sizeof (GccObjHead) + sizeof (GccObjEntry) * f->head.count,
      f->head.name_len);
}

gint
gcc_obj_at (const GccObjEntry * e, guint count, gint64 gap, gdouble seconds,
    gboolean nearest)
{
  const gint64 us = (gint64) floor (seconds * 1e6 + 0.5) + 1000;
  guint lo = 0, hi = count;
  gint best;
  if (count == 0)
    return -1;
  while (lo < hi) {             /* the first one after us */
    const guint mid = (lo + hi) / 2;
    if (e[mid].us > us)
      hi = mid;
    else
      lo = mid + 1;
  }
  /* the frame that has begun; the first one may be asked for a bit early */
  best = lo > 0 ? (gint) lo - 1 : 0;
  if (us - e[best].us > gap + 1000 && lo < count)
    best = (gint) lo;           /* a hole in the track */
  if (nearest && best + 1 < (gint) count
      && e[best + 1].us - (us - 1000) < (us - 1000) - e[best].us)
    best++;
  return ABS (e[best].us - us) < (count == 1 ? gap * 0.55 : gap * 1.05)
      ? best : -1;
}

gint
gcc_obj_file_at (const GccObjFile * f, gdouble seconds, gboolean nearest)
{
  return gcc_obj_at (f->entries, f->head.count, f->head.gap, seconds, nearest);
}

guint8 *
gcc_obj_file_load (const GccObjFile * f, gint i)
{
  const GccObjEntry *e = &f->entries[i];
  const gsize size = (gsize) e->mw * e->mh;
  const gchar *in = g_mapped_file_get_contents (f->map) + e->off;
  guint8 *out = g_malloc (size);
  GConverter *z = G_CONVERTER (g_zlib_decompressor_new
      (G_ZLIB_COMPRESSOR_FORMAT_ZLIB));
  gsize got = 0, used = 0;
  gboolean ok = TRUE;

  while (ok && got < size) {
    gsize r = 0, w = 0;
    const GConverterResult res = g_converter_convert (z, in + used,
        e->len - used, out + got, size - got, G_CONVERTER_INPUT_AT_END, &r, &w,
        NULL);
    ok = res != G_CONVERTER_ERROR;
    used += r;
    got += w;
    if (res == G_CONVERTER_FINISHED)
      break;
  }
  g_object_unref (z);
  if (ok && got == size)
    return out;
  g_free (out);
  return NULL;
}

/* ------------------------------------------------- shrink, grow, softness */

#define FAR 1e12f

/* Squared distances to the nearest 0 along a line (Felzenszwalb and
 * Huttenlocher: the lower envelope of parabolas). */
static void
distances_line (const gfloat * f, gfloat * d, gint n, gint * v, gfloat * z)
{
  gint k = 0;
  v[0] = 0;
  z[0] = -FAR;
  z[1] = FAR;
  for (gint q = 1; q < n; q++) {
    gfloat s;
    for (;;) {
      const gint p = v[k];
      s = ((f[q] + (gfloat) q * q) - (f[p] + (gfloat) p * p)) / (2.0f * (q -
              p));
      if (s > z[k] || k == 0)
        break;
      k--;
    }
    if (s <= z[k])
      s = z[k];
    v[++k] = q;
    z[k] = s;
    z[k + 1] = FAR;
  }
  k = 0;
  for (gint q = 0; q < n; q++) {
    while (z[k + 1] < q)
      k++;
    d[q] = (gfloat) (q - v[k]) * (q - v[k]) + f[v[k]];
  }
}

/* v grows (by > 0) or shrinks by that many texels. */
static void
grow_field (gfloat * v, gint w, gint h, gfloat by)
{
  const gsize size = (gsize) w * h;
  gfloat *d = g_new (gfloat, size);
  const gint n = MAX (w, h);
  gfloat *line = g_new (gfloat, n), *z = g_new (gfloat, n + 1);
  gint *p = g_new (gint, n);
  const gfloat most = (fabsf (by) + 2.0f);

  /* down and up the columns: the distance to the nearest texel that counts */
  for (gsize i = 0; i < size; i++)
    d[i] = (v[i] > 0.5f) == (by > 0.0f) ? 0.0f : 1e4f;
  for (gint y = 1; y < h; y++)
    for (gint x = 0; x < w; x++) {
      gfloat *o = d + (gsize) y * w + x;
      *o = MIN (*o, o[-w] + 1.0f);
    }
  for (gint y = h - 2; y >= 0; y--)
    for (gint x = 0; x < w; x++) {
      gfloat *o = d + (gsize) y * w + x;
      *o = MIN (*o, o[w] + 1.0f);
    }
  for (gint y = 0; y < h; y++) {
    gfloat *o = d + (gsize) y * w, *m = v + (gsize) y * w;
    gboolean any = FALSE;
    for (gint x = 0; x < w; x++) {
      any = any || o[x] < most;
      o[x] *= o[x];
    }
    if (!any)
      continue;
    distances_line (o, line, w, p, z);
    for (gint x = 0; x < w; x++) {
      const gfloat in = CLAMP (fabsf (by) + 0.5f - sqrtf (line[x]), 0.0f, 1.0f);
      m[x] = by > 0.0f ? MAX (m[x], in) : MIN (m[x], 1.0f - in);
    }
  }
  g_free (d);
  g_free (line);
  g_free (z);
  g_free (p);
}

/* Three box blurs: close to a gaussian. */
static void
blur_field (gfloat * v, gint w, gint h, gint r)
{
  const gint n = MAX (w, h);
  const gfloat k = 1.0f / (2 * r + 1);
  gfloat *t = g_new (gfloat, (gsize) w * h), *sum = g_new (gfloat, n);
  for (gint pass = 0; pass < 3; pass++) {
    for (gint y = 0; y < h; y++) {
      const gfloat *a = v + (gsize) y * w;
      gfloat *o = t + (gsize) y * w, s = 0.0f;
      for (gint x = -r; x <= r; x++)
        s += a[CLAMP (x, 0, w - 1)];
      for (gint x = 0; x < w; x++) {
        o[x] = s * k;
        s += a[MIN (x + r + 1, w - 1)] - a[MAX (x - r, 0)];
      }
    }
    memset (sum, 0, sizeof (gfloat) * w);
    for (gint y = -r; y <= r; y++) {
      const gfloat *a = t + (gsize) CLAMP (y, 0, h - 1) * w;
      for (gint x = 0; x < w; x++)
        sum[x] += a[x];
    }
    for (gint y = 0; y < h; y++) {
      const gfloat *in = t + (gsize) MIN (y + r + 1, h - 1) * w;
      const gfloat *out = t + (gsize) MAX (y - r, 0) * w;
      gfloat *o = v + (gsize) y * w;
      for (gint x = 0; x < w; x++) {
        o[x] = sum[x] * k;
        sum[x] += in[x] - out[x];
      }
    }
  }
  g_free (t);
  g_free (sum);
}

/* The mask goes on outside the picture as it is at its edge: softness and
 * shrinking must not eat in from there. */
static void
fill_outside (guint8 * v, gint w, gint h, gint x0, gint x1, gint y0, gint y1)
{
  if (x0 > x1 || y0 > y1)
    return;
  for (gint y = y0; y <= y1; y++) {
    guint8 *o = v + (gsize) y * w;
    memset (o, o[x0], x0);
    memset (o + x1 + 1, o[x1], w - 1 - x1);
  }
  for (gint y = 0; y < y0; y++)
    memcpy (v + (gsize) y * w, v + (gsize) y0 * w, w);
  for (gint y = y1 + 1; y < h; y++)
    memcpy (v + (gsize) y * w, v + (gsize) y1 * w, w);
}

GccObjField *
gcc_obj_field_new (guint8 * raw, const GccObjEntry * e, guint width,
    guint height, gdouble grow, gdouble soft)
{
  GccObjField *f = g_new0 (GccObjField, 1);
  const gint w = (gint) e->mw, h = (gint) e->mh;
  const gdouble px = e->w / w, py = e->h / h;   /* picture pixels per texel */
  const gfloat by = (gfloat) (grow / 1000.0 * height / py);
  const gint r = (gint) floor (soft / 100.0 * 0.03 * height / py + 0.5);

  f->ref = 1;
  f->w = w;
  f->h = h;
  f->x0 = (gfloat) (e->x / width);
  f->y0 = (gfloat) (e->y / height);
  f->kx = (gfloat) (width / e->w);
  f->ky = (gfloat) (height / e->h);
  f->v = raw;
  if (fabsf (by) >= 0.05f || r > 0) {
    gint x0 = w, x1 = -1, y0 = h, y1 = -1;
    const gint room = (gint) ceilf (MAX (by, 0.0f)) + 3 * r + 2;

    fill_outside (raw, w, h, MAX (0, (gint) ceil (-e->x / px - 0.5)),
        MIN (w - 1, (gint) floor ((width - e->x) / px - 0.5)),
        MAX (0, (gint) ceil (-e->y / py - 0.5)),
        MIN (h - 1, (gint) floor ((height - e->y) / py - 0.5)));
    /* only around the object */
    for (gint y = 0; y < h; y++) {
      const guint8 *a = raw + (gsize) y * w;
      gint l = 0, m = w - 1;
      while (l < w && a[l] == 0)
        l++;
      if (l == w)
        continue;
      while (a[m] == 0)
        m--;
      x0 = MIN (x0, l);
      x1 = MAX (x1, m);
      y0 = MIN (y0, y);
      y1 = y;
    }
    if (x1 >= 0) {
      gint bw, bh;
      gfloat *v;
      x0 = MAX (0, x0 - room);
      y0 = MAX (0, y0 - room);
      x1 = MIN (w - 1, x1 + room);
      y1 = MIN (h - 1, y1 + room);
      bw = x1 - x0 + 1;
      bh = y1 - y0 + 1;
      v = g_new (gfloat, (gsize) bw * bh);
      for (gint y = 0; y < bh; y++)
        for (gint x = 0; x < bw; x++)
          v[(gsize) y * bw + x] = raw[(gsize) (y0 + y) * w + x0 + x] / 255.0f;
      if (fabsf (by) >= 0.05f)
        grow_field (v, bw, bh, by);
      if (r > 0)
        blur_field (v, bw, bh, r);
      for (gint y = 0; y < bh; y++)
        for (gint x = 0; x < bw; x++)
          raw[(gsize) (y0 + y) * w + x0 + x] =
              (guint8) (CLAMP (v[(gsize) y * bw + x], 0.0f, 1.0f) * 255.0f
              + 0.5f);
      g_free (v);
    }
  }
  return f;
}

GccObjField *
gcc_obj_field_ref (GccObjField * f)
{
  g_atomic_int_inc (&f->ref);
  return f;
}

void
gcc_obj_field_unref (GccObjField * f)
{
  if (!f || !g_atomic_int_dec_and_test (&f->ref))
    return;
  g_free (f->v);
  g_free (f);
}
