/* GPU Cine Studio - "gcsrgbtoyuv": the CPU export's RGBA -> YUV step.
 *
 * videoconvert cuts the result of its RGB -> YUV matrix off instead of
 * rounding it: Y comes out 0.5, U 1 and V 0.4 code values too low on average,
 * up to 3 of 255 in the exported picture's blue - the export was darker and
 * yellower than the preview (GStreamer 1.28.8, every option tried). The GL
 * export has no such error (glcolorconvert). This element is its CPU twin:
 * BT.709 limited range, rounded, chroma = the average of the 2x2 (4:2:0)
 * pixels, so a CPU and a GL export of the same canvas agree too.
 *
 * Alpha is ignored: the render canvas is opaque.
 */
#include "gstcsrgbtoyuv.h"
#include <gst/video/video.h>

struct _GstCsRgbToYuv
{
  GstVideoFilter parent;
};

G_DEFINE_TYPE (GstCsRgbToYuv, gst_cs_rgb_to_yuv, GST_TYPE_VIDEO_FILTER)

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE ("RGBA")));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE
        ("{ I420, NV12, Y444, I420_10LE, P010_10LE }") ", colorimetry = bt709"));

#define SHIFT 16

/* Fixed-point rows of the matrix, already scaled to the output's code values. */
typedef struct
{
  gint32 yr, yg, yb, yo;
  gint32 ur, ug, ub, vr, vg, vb, co;    /* for the SUM of the chroma block's pixels */
} Matrix;

static void
matrix_init (Matrix * m, int depth, int block)
{
  const double kr = 0.2126, kb = 0.0722, kg = 1.0 - kr - kb;
  const double s = (double) (1 << (depth - 8)) * (1 << SHIFT) / 255.0;
  const double y = 219.0 * s, c = 224.0 * s / block;
  const gint32 half = 1 << (SHIFT - 1);

#define FIX(v) ((gint32) ((v) < 0 ? (v) - 0.5 : (v) + 0.5))
  m->yr = FIX (kr * y);
  m->yb = FIX (kb * y);
  m->yg = FIX (y) - m->yr - m->yb;      /* white is exactly 235 */
  m->yo = ((16 << (depth - 8)) << SHIFT) + half;
  m->ur = FIX (-kr / (2 * (1 - kb)) * c);
  m->ug = FIX (-kg / (2 * (1 - kb)) * c);
  m->ub = -m->ur - m->ug;       /* grey has exactly no chroma */
  m->vg = FIX (-kg / (2 * (1 - kr)) * c);
  m->vb = FIX (-kb / (2 * (1 - kr)) * c);
  m->vr = -m->vg - m->vb;
  m->co = ((128 << (depth - 8)) << SHIFT) + half;
#undef FIX
}

/* One 8-bit component of one row, one value per pixel. Separate so that the
 * compiler can vectorize it. */
__attribute__ ((optimize ("O3")))
static void
row8 (guint8 * restrict d, const guint8 * restrict p, gint w, gint32 cr,
    gint32 cg, gint32 cb, gint32 o)
{
  for (gint x = 0; x < w; x++)
    d[x] = (guint8) ((cr * p[4 * x] + cg * p[4 * x + 1]
            + cb * p[4 * x + 2] + o) >> SHIFT);
}

static GstFlowReturn
gst_cs_rgb_to_yuv_transform_frame (GstVideoFilter * filter,
    GstVideoFrame * in, GstVideoFrame * out)
{
  const gint w = GST_VIDEO_FRAME_WIDTH (in), h = GST_VIDEO_FRAME_HEIGHT (in);
  const guint8 *src = GST_VIDEO_FRAME_PLANE_DATA (in, 0);
  const gint sstride = GST_VIDEO_FRAME_PLANE_STRIDE (in, 0);
  const gboolean wide = GST_VIDEO_FRAME_COMP_DEPTH (out, 0) > 8;
  const gint up = GST_VIDEO_FORMAT_INFO_SHIFT (out->info.finfo, 0);     /* P010: 6 */
  const gint sub = GST_VIDEO_FORMAT_INFO_W_SUB (out->info.finfo, 1);    /* 1 = 4:2:0, 0 = 4:4:4 */
  Matrix m;

  matrix_init (&m, GST_VIDEO_FRAME_COMP_DEPTH (out, 0), sub ? 4 : 1);

  for (gint y = 0; y < h; y++) {
    const guint8 *p = src + (gsize) y * sstride;
    guint8 *d = (guint8 *) GST_VIDEO_FRAME_COMP_DATA (out, 0)
        + (gsize) y * GST_VIDEO_FRAME_COMP_STRIDE (out, 0);
    if (wide) {
      guint16 *d16 = (guint16 *) d;
      for (gint x = 0; x < w; x++)
        d16[x] = (guint16) (((m.yr * p[4 * x] + m.yg * p[4 * x + 1]
                    + m.yb * p[4 * x + 2] + m.yo) >> SHIFT) << up);
    } else {
      row8 (d, p, w, m.yr, m.yg, m.yb, m.yo);
    }
  }

  const gint cw = GST_VIDEO_FRAME_COMP_WIDTH (out, 1);
  const gint ch = GST_VIDEO_FRAME_COMP_HEIGHT (out, 1);
  const gint step = GST_VIDEO_FRAME_COMP_PSTRIDE (out, 1);
  for (gint y = 0; y < ch; y++) {
    const gint y0 = y << sub;
    const guint8 *p0 = src + (gsize) y0 * sstride;
    const guint8 *p1 = src + (gsize) MIN (y0 + sub, h - 1) * sstride;
    guint8 *du = (guint8 *) GST_VIDEO_FRAME_COMP_DATA (out, 1)
        + (gsize) y * GST_VIDEO_FRAME_COMP_STRIDE (out, 1);
    guint8 *dv = (guint8 *) GST_VIDEO_FRAME_COMP_DATA (out, 2)
        + (gsize) y * GST_VIDEO_FRAME_COMP_STRIDE (out, 2);
    if (wide && step == 4)      /* P010: GStreamer's format info says V is at byte 1, it is at 2 */
      dv = du + 2;
    if (!sub && !wide) {        /* Y444 */
      row8 (du, p0, cw, m.ur, m.ug, m.ub, m.co);
      row8 (dv, p0, cw, m.vr, m.vg, m.vb, m.co);
      continue;
    }
    for (gint x = 0; x < cw; x++) {
      const gint a = (x << sub) * 4;
      gint r = p0[a], g = p0[a + 1], b = p0[a + 2];
      if (sub) {
        const gint e = MIN ((x << sub) + 1, w - 1) * 4;
        r += p0[e] + p1[a] + p1[e];
        g += p0[e + 1] + p1[a + 1] + p1[e + 1];
        b += p0[e + 2] + p1[a + 2] + p1[e + 2];
      }
      const gint u = (m.ur * r + m.ug * g + m.ub * b + m.co) >> SHIFT;
      const gint v = (m.vr * r + m.vg * g + m.vb * b + m.co) >> SHIFT;
      if (wide) {
        *(guint16 *) (du + (gsize) x * step) = (guint16) (u << up);
        *(guint16 *) (dv + (gsize) x * step) = (guint16) (v << up);
      } else {
        du[(gsize) x * step] = (guint8) u;
        dv[(gsize) x * step] = (guint8) v;
      }
    }
  }
  return GST_FLOW_OK;
}

/* Same size and rate on both sides; format and colour description are ours. */
static GstCaps *
gst_cs_rgb_to_yuv_transform_caps (GstBaseTransform * trans,
    GstPadDirection direction, GstCaps * caps, GstCaps * filter)
{
  GstCaps *any = gst_caps_copy (caps), *tmpl, *ret;

  for (guint i = 0; i < gst_caps_get_size (any); i++)
    gst_structure_remove_fields (gst_caps_get_structure (any, i), "format",
        "colorimetry", "chroma-site", NULL);
  tmpl = gst_static_pad_template_get_caps (direction == GST_PAD_SINK ?
      &src_template : &sink_template);
  ret = gst_caps_intersect_full (any, tmpl, GST_CAPS_INTERSECT_FIRST);
  gst_caps_unref (any);
  gst_caps_unref (tmpl);
  if (filter) {
    GstCaps *t = gst_caps_intersect_full (filter, ret, GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref (ret);
    ret = t;
  }
  return ret;
}

static void
gst_cs_rgb_to_yuv_class_init (GstCsRgbToYuvClass * klass)
{
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "RGBA to BT.709 YUV, rounded (CPU)", "Filter/Converter/Video",
      "Converts the RGBA canvas for the encoder without videoconvert's bias",
      "GPU Cine Studio");
  GST_BASE_TRANSFORM_CLASS (klass)->transform_caps =
      GST_DEBUG_FUNCPTR (gst_cs_rgb_to_yuv_transform_caps);
  GST_VIDEO_FILTER_CLASS (klass)->transform_frame =
      GST_DEBUG_FUNCPTR (gst_cs_rgb_to_yuv_transform_frame);
}

static void
gst_cs_rgb_to_yuv_init (GstCsRgbToYuv * self)
{
}

gboolean
gst_cs_rgb_to_yuv_register (void)
{
  return gst_element_register (NULL, "gcsrgbtoyuv", GST_RANK_NONE,
      GST_TYPE_CS_RGB_TO_YUV);
}
