/* GPU Cine Studio - "gcsgrade": one colour-grade "corrector" node on the CPU.
 *
 * The CPU twin of "gccgrade" (src/core/gl/gstglgrade.c): a GstVideoFilter
 * on RGBA frames, in place. Same properties, defaults and maths - all of it
 * comes from src/core/gl/gstgradecommon.h, where the formulas are
 * documented. Used by the "corrector" registry entry when the timeline is
 * not in GL mode (CPU mode, export without GL), so CPU mode never touches
 * the GPU for a grade.
 *
 * Steps 1-6 depend on one channel's own value only, so they are evaluated
 * once per frame for all 256 possible 8-bit inputs per channel
 * (gcc_grade_channel(), float, the GPU's expression order; the same for
 * lum-mix's master-only reference, gcc_grade_ref()); steps 7-12 (lum mix,
 * shadows/highlights, hue, saturation, color boost, clamp and the curves)
 * then run per pixel, the curves with the same 8-bit
 * table and linear interpolation as the GPU texture lookup.
 */

#include "gstcsgrade.h"
#include "../gl/gstgradecommon.h"

#include <gst/video/video.h>

GST_DEBUG_CATEGORY_STATIC (gst_cs_grade_debug);
#define GST_CAT_DEFAULT gst_cs_grade_debug

struct _GstCsGrade
{
  GstVideoFilter parent;

  GMutex lock;
  GccGradeParams params;
  guint8 table[CURVE_TABLE_SIZE * 4];
  gboolean table_identity;
};

G_DEFINE_TYPE (GstCsGrade, gst_cs_grade, GST_TYPE_VIDEO_FILTER)

#define CAPS_STR GST_VIDEO_CAPS_MAKE ("RGBA")

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS (CAPS_STR));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS (CAPS_STR));

static inline guint8
to_byte (gfloat v)
{
  /* v already clamped to [0,1] */
  return (guint8) (v * 255.0f + 0.5f);
}

/* The GPU's GL_LINEAR lookup of the 256x1 table at u = (y*255+0.5)/256:
 * texel position y*255, interpolated between the two neighbouring entries. */
static inline gfloat
curve_lookup (const guint8 * table, int c, gfloat y)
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

static GstFlowReturn
gst_cs_grade_transform_frame_ip (GstVideoFilter * filter, GstVideoFrame * frame)
{
  GstCsGrade *self = GST_CS_GRADE (filter);
  GccGradeConsts k;
  guint8 table[CURVE_TABLE_SIZE * 4];
  gboolean use_curves;
  gfloat lut[3][256], ref[256];

  g_mutex_lock (&self->lock);
  gcc_grade_derive (&self->params, self->table, &k);
  use_curves = !self->table_identity;
  if (use_curves)
    memcpy (table, self->table, sizeof (table));
  g_mutex_unlock (&self->lock);

  if (k.neutral && !use_curves)
    return GST_FLOW_OK;

  for (int c = 0; c < 3; c++)
    for (int i = 0; i < 256; i++)
      lut[c][i] = gcc_grade_channel (&k, c, (gfloat) i / 255.0f);
  if (k.use_lummix > 0.5f)
    for (int i = 0; i < 256; i++)
      ref[i] = gcc_grade_ref (&k, (gfloat) i / 255.0f);
  const gboolean mid = k.use_lummix > 0.5f || k.use_tonal > 0.5f
      || k.use_hue > 0.5f;
  const gboolean boost = k.use_boost > 0.5f;
  const gboolean clip = k.use_clip > 0.5f;

  const gint w = GST_VIDEO_FRAME_WIDTH (frame);
  const gint h = GST_VIDEO_FRAME_HEIGHT (frame);
  const gint stride = GST_VIDEO_FRAME_PLANE_STRIDE (frame, 0);
  guint8 *data = GST_VIDEO_FRAME_PLANE_DATA (frame, 0);
  const gfloat sat = k.saturation;

  for (gint yy = 0; yy < h; yy++) {
    guint8 *p = data + (gsize) yy * stride;
    for (gint x = 0; x < w; x++, p += 4) {
      gfloat r = lut[0][p[0]], g = lut[1][p[1]], b = lut[2][p[2]];
      if (mid) {
        gfloat y[3] = { r, g, b };
        const gfloat rf[3] = { ref[p[0]], ref[p[1]], ref[p[2]] };
        gcc_grade_mid (&k, y, rf);
        r = y[0];
        g = y[1];
        b = y[2];
      }
      gfloat l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
      r = l + (r - l) * sat;
      g = l + (g - l) * sat;
      b = l + (b - l) * sat;
      if (boost) {
        gfloat y[3] = { r, g, b };
        gcc_grade_boost (&k, y);
        r = y[0];
        g = y[1];
        b = y[2];
      }
      const gfloat cr = r, cg = g, cb = b;      /* before the clamp */
      r = CLAMP (r, 0.0f, 1.0f);
      g = CLAMP (g, 0.0f, 1.0f);
      b = CLAMP (b, 0.0f, 1.0f);
      if (use_curves) {
        r = curve_lookup (table, 0, r);
        g = curve_lookup (table, 1, g);
        b = curve_lookup (table, 2, b);
      }
      if (clip) {
        r = gcc_grade_clip (&k, 0, r, cr);
        g = gcc_grade_clip (&k, 1, g, cg);
        b = gcc_grade_clip (&k, 2, b, cb);
      }
      p[0] = to_byte (r);
      p[1] = to_byte (g);
      p[2] = to_byte (b);
      /* p[3] (alpha) unchanged */
    }
  }
  return GST_FLOW_OK;
}

/* Keyframed properties (GstBaseTransform does not sync them itself): the
 * buffer's STREAM time, the same base gccgrade syncs on. */
static void
gst_cs_grade_before_transform (GstBaseTransform * trans, GstBuffer * buf)
{
  GstClockTime pts = GST_BUFFER_PTS (buf);
  GstClockTime st = gst_segment_to_stream_time (&trans->segment,
      GST_FORMAT_TIME, pts);
  if (GST_CLOCK_TIME_IS_VALID (st))
    gst_object_sync_values (GST_OBJECT (trans), st);
}

static void
gst_cs_grade_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstCsGrade *self = GST_CS_GRADE (object);
  gboolean curves = FALSE;

  g_mutex_lock (&self->lock);
  if (!gcc_grade_set_property (&self->params, prop_id, value, &curves))
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  if (curves)
    self->table_identity =
        gcc_grade_build_curve_table (&self->params, self->table);
  g_mutex_unlock (&self->lock);
}

static void
gst_cs_grade_get_property (GObject * object, guint prop_id,
    GValue * value, GParamSpec * pspec)
{
  GstCsGrade *self = GST_CS_GRADE (object);

  g_mutex_lock (&self->lock);
  if (!gcc_grade_get_property (&self->params, prop_id, value))
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  g_mutex_unlock (&self->lock);
}

static void
gst_cs_grade_finalize (GObject * object)
{
  GstCsGrade *self = GST_CS_GRADE (object);

  gcc_grade_params_clear (&self->params);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_cs_grade_parent_class)->finalize (object);
}

static void
gst_cs_grade_class_init (GstCsGradeClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstVideoFilterClass *vf_class = GST_VIDEO_FILTER_CLASS (klass);

  gobject_class->set_property = gst_cs_grade_set_property;
  gobject_class->get_property = gst_cs_grade_get_property;
  gobject_class->finalize = gst_cs_grade_finalize;

  gcc_grade_install_properties (gobject_class);

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "Colour grade corrector (CPU)", "Filter/Effect/Video",
      "Lift/gamma/gain/offset, contrast, saturation, white balance and "
      "curves on the CPU (one colour-grade node; CPU twin of gccgrade)",
      "GPU Cine Studio");

  GST_BASE_TRANSFORM_CLASS (klass)->before_transform =
      GST_DEBUG_FUNCPTR (gst_cs_grade_before_transform);
  vf_class->transform_frame_ip =
      GST_DEBUG_FUNCPTR (gst_cs_grade_transform_frame_ip);
}

static void
gst_cs_grade_init (GstCsGrade * self)
{
  g_mutex_init (&self->lock);
  gcc_grade_params_init (&self->params);
  self->table_identity =
      gcc_grade_build_curve_table (&self->params, self->table);
}

gboolean
gst_cs_grade_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_cs_grade_debug, "gcsgrade", 0,
      "CPU colour grade corrector");
  return gst_element_register (NULL, "gcsgrade", GST_RANK_NONE,
      GST_TYPE_CS_GRADE);
}
