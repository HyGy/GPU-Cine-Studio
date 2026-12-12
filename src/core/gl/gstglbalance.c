/* GPU Cine Studio - "gccbalance": GPU port of GStreamer's "videobalance".
 *
 * Same properties and ranges as the CPU element (brightness -1..1, contrast
 * 0..2, hue -1..1, saturation 0..2, all animatable) and the same maths on the
 * source's own Y/Cb/Cr codes (gstvideobalance.c update_tables), see
 * gstglyuvcommon.h for the code recovery and the "source-colorimetry" property:
 *
 *   Y'  = rint (clamp (16 + (Y - 16) * contrast + brightness * 255, 0, 255))
 *   U'  = rint (clamp (128 + (Cb cos(pi hue) + Cr sin(pi hue)) * saturation, 0, 255))
 *   V'  = rint (clamp (128 + (-Cb sin(pi hue) + Cr cos(pi hue)) * saturation, 0, 255))
 *
 * The Y table and the 256x256 U/V table are built on the CPU with the CPU
 * element's own double arithmetic and looked up in the shader, so they match
 * exactly. The neutral setting returns the input texel unchanged (the CPU element goes
 * into passthrough there).
 */

#include "gstglbalance.h"
#include "gstglyuvcommon.h"
#include <math.h>

GST_DEBUG_CATEGORY_STATIC (gst_gl_balance_debug);
#define GST_CAT_DEFAULT gst_gl_balance_debug

enum
{
  PROP_0,
  PROP_CONTRAST,
  PROP_BRIGHTNESS,
  PROP_HUE,
  PROP_SATURATION,
  PROP_SOURCE_COLORIMETRY,
};

struct _GstGLGccBalance
{
  GstGLFilter parent;

  /* properties: written on the app/streaming thread, read on the GL thread */
  GMutex lock;
  gdouble contrast, brightness, hue, saturation;
  gchar *colorimetry;
  GccYuvMatrix matrix;

  /* GL-thread-only */
  GstGLShader *shader;
  guint lut_tex;
  gdouble lut_params[4];        /* contrast, brightness, hue, saturation */
  gboolean lut_valid;
};

G_DEFINE_TYPE (GstGLGccBalance, gst_gl_gcc_balance, GST_TYPE_GL_FILTER)

/* 256x257 table: texel (V, U) = (U', V') for the chroma rows 0..255
 * (tableu/tablev of gstvideobalance.c), row 256 = tabley in R. */
static const gchar *balance_frag_body =
    "vec3 gcc_effect (vec3 yuv)\n"
    "{\n"
    "  float y = floor (TEX2D (lut, vec2 ((yuv.x + 0.5) / 256.0,\n"
    "      256.5 / 257.0)).r * 255.0 + 0.5);\n"
    "  vec2 uv = TEX2D (lut, vec2 ((yuv.z + 0.5) / 256.0,\n"
    "      (yuv.y + 0.5) / 257.0)).rg * 255.0;\n"

    "  return vec3 (y, uv);\n"
    "}\n";

/* Same arithmetic as gst_video_balance_update_tables(), verbatim. */
static void
gst_gl_gcc_balance_upload (GstGLGccBalance * self, GstGLContext * context,
    gdouble contrast, gdouble brightness, gdouble hue, gdouble saturation)
{
  guint8 *data;
  gdouble y, u, v, hue_cos, hue_sin;
  gint i, j;

  if (self->lut_valid && self->lut_tex && self->lut_params[0] == contrast &&
      self->lut_params[1] == brightness && self->lut_params[2] == hue &&
      self->lut_params[3] == saturation)
    return;

  data = g_malloc0 (256 * 257 * 4);
  for (i = 0; i < 256; i++) {
    y = 16 + ((i - 16) * contrast + brightness * 255);
    if (y < 0)
      y = 0;
    else if (y > 255)
      y = 255;
    data[(256 * 256 + i) * 4] = rint (y);
    data[(256 * 256 + i) * 4 + 3] = 255;
  }
  hue_cos = cos (G_PI * hue);
  hue_sin = sin (G_PI * hue);
  for (i = -128; i < 128; i++) {
    for (j = -128; j < 128; j++) {
      u = 128 + ((i * hue_cos + j * hue_sin) * saturation);
      v = 128 + ((-i * hue_sin + j * hue_cos) * saturation);
      if (u < 0)
        u = 0;
      else if (u > 255)
        u = 255;
      if (v < 0)
        v = 0;
      else if (v > 255)
        v = 255;
      guint8 *p = data + ((i + 128) * 256 + (j + 128)) * 4;
      p[0] = rint (u);
      p[1] = rint (v);
      p[3] = 255;
    }
  }
  gcc_lut_upload (context, &self->lut_tex, 256, 257, data);
  g_free (data);
  self->lut_params[0] = contrast;
  self->lut_params[1] = brightness;
  self->lut_params[2] = hue;
  self->lut_params[3] = saturation;
  self->lut_valid = TRUE;
}

static gboolean
gst_gl_gcc_balance_filter_texture (GstGLFilter * filter, GstGLMemory * in,
    GstGLMemory * out)
{
  GstGLGccBalance *self = GST_GL_GCC_BALANCE (filter);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  gdouble contrast, brightness, hue, saturation;
  GccYuvMatrix m;

  /* Keyframed properties are synced against the buffer actually being
   * rendered, on the GL thread, in STREAM time (see gstglbrightcontrast.c). */
  {
    GstClockTime pts = GST_BUFFER_PTS (filter->inbuf);
    GstClockTime st = gst_segment_to_stream_time (
        &GST_BASE_TRANSFORM (filter)->segment, GST_FORMAT_TIME, pts);
    gst_object_sync_values (GST_OBJECT (self),
        GST_CLOCK_TIME_IS_VALID (st) ? st : pts);
  }

  if (!self->shader) {
    GError *err = NULL;
    self->shader = gcc_yuv_build_shader (context, balance_frag_body, &err);
    if (!self->shader) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("failed to compile balance shader: %s",
              err ? err->message : "unknown"));
      g_clear_error (&err);
      return FALSE;
    }
  }

  g_mutex_lock (&self->lock);
  contrast = self->contrast;
  brightness = self->brightness;
  hue = self->hue;
  saturation = self->saturation;
  m = self->matrix;
  g_mutex_unlock (&self->lock);

  gst_gl_gcc_balance_upload (self, context, contrast, brightness, hue,
      saturation);
  gst_gl_shader_use (self->shader);
  gcc_yuv_set_matrix_uniforms (self->shader, &m,
      contrast == 1.0 && brightness == 0.0 && hue == 0.0 && saturation == 1.0);
  gcc_lut_bind (context, self->shader, self->lut_tex);

  gst_gl_filter_render_to_target_with_shader (filter, in, out, self->shader);
  return TRUE;
}

static void
gst_gl_gcc_balance_gl_stop (GstGLBaseFilter * base)
{
  GstGLGccBalance *self = GST_GL_GCC_BALANCE (base);

  if (self->lut_tex && base->context) {
    base->context->gl_vtable->DeleteTextures (1, &self->lut_tex);
    self->lut_tex = 0;
    self->lut_valid = FALSE;
  }
  if (self->shader) {
    gst_object_unref (self->shader);
    self->shader = NULL;
  }
  GST_GL_BASE_FILTER_CLASS (gst_gl_gcc_balance_parent_class)->gl_stop (base);
}

static void
gst_gl_gcc_balance_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstGLGccBalance *self = GST_GL_GCC_BALANCE (object);

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_CONTRAST:
      self->contrast = g_value_get_double (value);
      break;
    case PROP_BRIGHTNESS:
      self->brightness = g_value_get_double (value);
      break;
    case PROP_HUE:
      self->hue = g_value_get_double (value);
      break;
    case PROP_SATURATION:
      self->saturation = g_value_get_double (value);
      break;
    case PROP_SOURCE_COLORIMETRY:
      g_free (self->colorimetry);
      self->colorimetry = g_value_dup_string (value);
      if (!gcc_yuv_matrix_from_string (self->colorimetry, &self->matrix))
        GST_WARNING_OBJECT (self, "unusable colorimetry '%s', using %s",
            self->colorimetry ? self->colorimetry : "(null)",
            GCC_DEFAULT_COLORIMETRY);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_gcc_balance_get_property (GObject * object, guint prop_id,
    GValue * value, GParamSpec * pspec)
{
  GstGLGccBalance *self = GST_GL_GCC_BALANCE (object);

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_CONTRAST:
      g_value_set_double (value, self->contrast);
      break;
    case PROP_BRIGHTNESS:
      g_value_set_double (value, self->brightness);
      break;
    case PROP_HUE:
      g_value_set_double (value, self->hue);
      break;
    case PROP_SATURATION:
      g_value_set_double (value, self->saturation);
      break;
    case PROP_SOURCE_COLORIMETRY:
      g_value_set_string (value, self->colorimetry);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_gcc_balance_finalize (GObject * object)
{
  GstGLGccBalance *self = GST_GL_GCC_BALANCE (object);

  g_free (self->colorimetry);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_gl_gcc_balance_parent_class)->finalize (object);
}

static void
gst_gl_gcc_balance_class_init (GstGLGccBalanceClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  const GParamFlags f = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
      GST_PARAM_CONTROLLABLE;

  gobject_class->set_property = gst_gl_gcc_balance_set_property;
  gobject_class->get_property = gst_gl_gcc_balance_get_property;
  gobject_class->finalize = gst_gl_gcc_balance_finalize;

  g_object_class_install_property (gobject_class, PROP_CONTRAST,
      g_param_spec_double ("contrast", "Contrast", "contrast",
          0.0, 2.0, 1.0, f));
  g_object_class_install_property (gobject_class, PROP_BRIGHTNESS,
      g_param_spec_double ("brightness", "Brightness", "brightness",
          -1.0, 1.0, 0.0, f));
  g_object_class_install_property (gobject_class, PROP_HUE,
      g_param_spec_double ("hue", "Hue", "hue", -1.0, 1.0, 0.0, f));
  g_object_class_install_property (gobject_class, PROP_SATURATION,
      g_param_spec_double ("saturation", "Saturation", "saturation",
          0.0, 2.0, 1.0, f));
  g_object_class_install_property (gobject_class, PROP_SOURCE_COLORIMETRY,
      g_param_spec_string ("source-colorimetry", "Source colorimetry",
          "Colorimetry of the clip's own YUV data (GstVideoColorimetry string "
          "or \"rgb\" for RGB sources): the matrix/range used to recover the "
          "decoder's Y/Cb/Cr codes", GCC_DEFAULT_COLORIMETRY,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  gst_element_class_set_static_metadata (element_class,
      "Video balance (GPU)", "Filter/Effect/Video",
      "GStreamer videobalance-compatible brightness/contrast/hue/saturation "
      "on the GPU", "GPU Cine Studio");

  GST_GL_BASE_FILTER_CLASS (klass)->gl_stop = gst_gl_gcc_balance_gl_stop;
  GST_GL_FILTER_CLASS (klass)->filter_texture =
      gst_gl_gcc_balance_filter_texture;

  gst_gl_filter_add_rgba_pad_templates (GST_GL_FILTER_CLASS (klass));
}

static void
gst_gl_gcc_balance_init (GstGLGccBalance * self)
{
  g_mutex_init (&self->lock);
  self->contrast = 1.0;
  self->brightness = 0.0;
  self->hue = 0.0;
  self->saturation = 1.0;
  self->colorimetry = g_strdup (GCC_DEFAULT_COLORIMETRY);
  gcc_yuv_matrix_from_string (self->colorimetry, &self->matrix);
}

gboolean
gst_gl_balance_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_gl_balance_debug, "gccbalance", 0,
      "GPU video balance");
  return gst_element_register (NULL, "gccbalance", GST_RANK_NONE,
      GST_TYPE_GL_GCC_BALANCE);
}
