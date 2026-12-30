/* GPU Cine Studio - see gstgradepicture.h */
#include "gstgradepicture.h"
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

static GMutex lock;
static GHashTable *cache;       /* key -> GccPicture, not a reference */
static GccPictureLoader loader;

void
gcc_picture_set_loader (GccPictureLoader l)
{
  g_atomic_pointer_set (&loader, l);
}

static guint8 *
read_pam (const gchar * path, gint max, gint * w, gint * h)
{
  gchar *data = NULL;
  gsize len = 0;
  guint8 *px = NULL;
  gint at = 0;
  if (g_file_get_contents (path, &data, &len, NULL)
      && sscanf (data, "P7 WIDTH %d HEIGHT %d DEPTH 4 MAXVAL 255 TUPLTYPE "
          "RGB_ALPHA ENDHDR%n", w, h, &at) == 2 && at > 0
      && *w > 0 && *h > 0 && *w <= max && *h <= max
      && len >= (gsize) at + 1 + (gsize) * w * *h * 4)
    px = g_memdup2 (data + at + 1, (gsize) * w * *h * 4);
  g_free (data);
  return px;
}

GccPicture *
gcc_picture_get (const gchar * path, GError ** error)
{
  GStatBuf st;
  GccPictureLoader load = g_atomic_pointer_get (&loader);
  GccPicture *p, *other;
  gchar *key;

  if (!path || !*path || g_stat (path, &st) != 0) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
        "cannot open picture '%s'", path ? path : "");
    return NULL;
  }
  key = g_strdup_printf ("%s|%" G_GINT64_FORMAT "|%" G_GINT64_FORMAT, path,
      (gint64) st.st_mtime, (gint64) st.st_size);
  g_mutex_lock (&lock);
  p = cache ? g_hash_table_lookup (cache, key) : NULL;
  if (p)
    p->refcount++;
  g_mutex_unlock (&lock);
  if (p) {
    g_free (key);
    return p;
  }

  p = g_new0 (GccPicture, 1);
  p->refcount = 1;
  p->key = key;
  p->lev[0].px = (load ? load : read_pam) (path, GCC_PIC_MAX, &p->lev[0].w,
      &p->lev[0].h);
  if (!p->lev[0].px) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
        "'%s' is not a picture that can be read", path);
    g_free (key);
    g_free (p);
    return NULL;
  }
  for (gsize i = 0; i < (gsize) p->lev[0].w * p->lev[0].h; i++) {
    guint8 *x = p->lev[0].px + i * 4;
    if (x[3] != 255)
      for (gint c = 0; c < 3; c++)
        x[c] = (guint8) ((x[c] * x[3] + 127) / 255);
  }
  for (p->n = 1; p->n < GCC_PIC_LEVELS; p->n++) {
    const GccPicLevel *a = &p->lev[p->n - 1];
    GccPicLevel *b = &p->lev[p->n];
    if (a->w < 2 || a->h < 2)
      break;
    b->w = a->w / 2;
    b->h = a->h / 2;
    b->px = g_malloc ((gsize) b->w * b->h * 4);
    for (gint y = 0; y < b->h; y++) {
      const guint8 *s = a->px + (gsize) y * 2 * a->w * 4;
      const guint8 *t = s + (gsize) a->w * 4;
      guint8 *o = b->px + (gsize) y * b->w * 4;
      for (gint x = 0; x < b->w * 4; x++) {
        const gint i = (x / 4) * 8 + x % 4;
        o[x] = (guint8) ((s[i] + s[i + 4] + t[i] + t[i + 4] + 2) / 4);
      }
    }
  }

  g_mutex_lock (&lock);
  if (!cache)
    cache = g_hash_table_new (g_str_hash, g_str_equal);
  other = g_hash_table_lookup (cache, key);
  if (other)                    /* read twice at the same time: the first one */
    other->refcount++;
  else
    g_hash_table_insert (cache, key, p);
  g_mutex_unlock (&lock);
  if (other) {
    p->key = g_strdup (key);    /* (not in the table) */
    g_free (key);
    gcc_picture_unref (p);
    return other;
  }
  return p;
}

GccPicture *
gcc_picture_ref (GccPicture * p)
{
  if (p) {
    g_mutex_lock (&lock);
    p->refcount++;
    g_mutex_unlock (&lock);
  }
  return p;
}

void
gcc_picture_unref (GccPicture * p)
{
  gboolean last;
  if (!p)
    return;
  g_mutex_lock (&lock);
  last = --p->refcount == 0;
  if (last && cache && g_hash_table_lookup (cache, p->key) == p)
    g_hash_table_remove (cache, p->key);
  g_mutex_unlock (&lock);
  if (!last)
    return;
  for (gint i = 0; i < p->n; i++)
    g_free (p->lev[i].px);
  g_free (p->key);
  g_free (p);
}
