/* GPU Cine Studio - the still pictures of a grade's Media nodes, shared by
 * gccgradegraph and gcsgradegraph. A file is read once and kept as long as
 * somebody uses it, with half, quarter, ... sizes (GccPicLevel), so that both
 * take the same one and mix the same four points of it. */
#pragma once
#include <glib.h>

G_BEGIN_DECLS

#define GCC_PIC_MAX 4096        /* a longer side is made this long */
#define GCC_PIC_LEVELS 13

typedef struct
{
  gint w, h;
  guint8 *px;                   /* RGBA, colours times alpha, top row first */
} GccPicLevel;

typedef struct
{
  gint refcount;
  gchar *key;
  gint n;
  GccPicLevel lev[GCC_PIC_LEVELS];
} GccPicture;

/* Reads a file as RGBA (not multiplied), no side longer than `max`; g_malloc,
 * NULL: it cannot. The app sets one that knows all formats; without it only
 * binary PAM files with four channels are read (the tests). Any thread. */
typedef guint8 *(*GccPictureLoader) (const gchar * path, gint max, gint * w,
    gint * h);
void gcc_picture_set_loader (GccPictureLoader loader);

GccPicture *gcc_picture_get (const gchar * path, GError ** error);
GccPicture *gcc_picture_ref (GccPicture * p);
void gcc_picture_unref (GccPicture * p);

G_END_DECLS
