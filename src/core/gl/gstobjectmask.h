/* GPU Cine Studio - object masks: the file that keeps them, and the finished
 * mask of one frame.
 *
 * One C file for everything that shows or uses an object mask: the grade
 * elements (gstgradegraphcommon.h, GPU and CPU), and the coloured mask over
 * the picture (src/core/ml/ObjectMask.cpp) - so what is seen is what is used.
 *
 * A file never changes once it is written (a correction is another file):
 *   "GCSMASK1", GccObjHead, GccObjEntry x count, name (UTF-8), then the masks,
 *   each a zlib stream of mw x mh bytes (0 = not the object .. 255).
 * Little-endian. A mask covers the rectangle x, y, w, h of the media picture
 * (in its pixels; it may reach over the edge), so a small object keeps its detail.
 */
#ifndef __GST_OBJECT_MASK_H__
#define __GST_OBJECT_MASK_H__

#include <glib.h>

G_BEGIN_DECLS

#define GCC_OBJ_MAGIC "GCSMASK1"
#define GCC_OBJ_MAX_SIDE 4096

typedef struct
{
  guint32 width, height;        /* the media picture */
  guint32 count, name_len;
  gint64 gap;                   /* us from one frame to the next */
} GccObjHead;

typedef struct
{
  gint64 us;                    /* media time of the frame, ascending */
  gdouble x, y, w, h;
  guint32 mw, mh;
  guint32 len;                  /* bytes of the zlib stream ... */
  guint32 seen;                 /* 0: the object is not in this frame */
  guint64 off;                  /* ... and where it is in the file */
} GccObjEntry;

typedef struct _GccObjFile GccObjFile;

/* The open file (shared: one per path). NULL + error: there is none / broken. */
GccObjFile *gcc_obj_file_get (const gchar * path, GError ** error);
GccObjFile *gcc_obj_file_ref (GccObjFile * f);
void gcc_obj_file_unref (GccObjFile * f);
const GccObjHead *gcc_obj_file_head (const GccObjFile * f);
const GccObjEntry *gcc_obj_file_entry (const GccObjFile * f, guint i);
gchar *gcc_obj_file_name (const GccObjFile * f);

/* The entry that counts for the picture shown at `seconds` (media), -1 = none.
 * Entries of one track are the frames of the media: the last one that has begun,
 * or (nearest) the one that begins closest to it.
 * A file with one entry is a clicked frame and counts for that one only. */
gint gcc_obj_at (const GccObjEntry * e, guint count, gint64 gap,
    gdouble seconds, gboolean nearest);
gint gcc_obj_file_at (const GccObjFile * f, gdouble seconds,
    gboolean nearest);
/* The answer of the two above may be the frame beside, at the ends of a track. TRUE:
 * entry i is the very frame. Of several files the last one with the very frame
 * counts, and only when there is none the last one with a frame beside. */
gboolean gcc_obj_is_frame (gint64 us, gint64 gap, gdouble seconds,
    gboolean nearest);

/* mw x mh bytes (g_free), NULL when the file is damaged. */
guint8 *gcc_obj_file_load (const GccObjFile * f, gint i);

/* The finished mask of one frame: w x h bytes over a part of the picture. In a
 * point u, v (0..1 of the picture, v down): x = (u - x0) * kx, y = (v - y0) * ky;
 * outside 0..1 it is 0, inside it is v[] interpolated (texel centres). */
typedef struct
{
  gint w, h;
  gfloat x0, y0, kx, ky;
  guint8 *v;
  gint ref;
} GccObjField;

/* raw: mw x mh over e's rectangle (taken over). grow: 1/1000 of the picture's
 * height, soft 0..100. */
GccObjField *gcc_obj_field_new (guint8 * raw, const GccObjEntry * e,
    guint width, guint height, gdouble grow, gdouble soft);
GccObjField *gcc_obj_field_ref (GccObjField * f);
void gcc_obj_field_unref (GccObjField * f);

static inline gfloat
gcc_obj_field_at (const GccObjField * f, gfloat u, gfloat v)
{
  const gfloat x = (u - f->x0) * f->kx, y = (v - f->y0) * f->ky;
  gfloat px, py, fx, fy;
  gint x0, y0, x1, y1;
  const guint8 *a, *b;
  if (x < 0.0f || y < 0.0f || x > 1.0f || y > 1.0f)
    return 0.0f;
  px = x * (gfloat) f->w - 0.5f;
  py = y * (gfloat) f->h - 0.5f;
  px = px < 0.0f ? 0.0f : px;
  py = py < 0.0f ? 0.0f : py;
  x0 = MIN ((gint) px, f->w - 1);
  y0 = MIN ((gint) py, f->h - 1);
  x1 = MIN (x0 + 1, f->w - 1);
  y1 = MIN (y0 + 1, f->h - 1);
  fx = px - (gfloat) x0;
  fy = py - (gfloat) y0;
  a = f->v + (gsize) y0 * f->w;
  b = f->v + (gsize) y1 * f->w;
  return ((a[x0] * (1.0f - fx) + a[x1] * fx) * (1.0f - fy)
      + (b[x0] * (1.0f - fx) + b[x1] * fx) * fy) / 255.0f;
}

G_END_DECLS
#endif
