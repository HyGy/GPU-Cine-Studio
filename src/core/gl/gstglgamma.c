/* GPU Cine Studio - "gccgamma": GPU port of GStreamer's "gamma" element.
 *
 * Same property as the CPU element ("gamma", 0.01..10, default 1, animatable)
 * and the same maths, evaluated per pixel on the source's own Y code (see
 * gstglyuvcommon.h for how the code is recovered from the RGBA texture and
 * why the non-user "source-colorimetry" property exists):
 *
 *   Y' = floor (255 * (Y / 255) ^ (1 / gamma) + 0.5)   (Y on the raw 0..255
 *        code scale, also for limited range) ; chroma untouched.
 *
 * The 256-entry table is built on the CPU with the CPU element's own double
 * arithmetic and looked up in the shader, so it matches exactly.
 *
 * gamma == 1.0 returns the input texel unchanged (the CPU element goes into
 * passthrough there).
 */

#include "gstglgamma.h"
#include "gstglyuvcommon.h"
#include <math.h>

GST_DEBUG_CATEGORY_STATIC (gst_gl_gamma_debug);
#define GST_CAT_DEFAULT gst_gl_gamma_debug

enum
{
  PROP_0,
  PROP_GAMMA,
  PROP_SOURCE_COLORIMETRY,
};

struct _GstGLGccGamma
{
  GstGLFilter parent;

  /* properties: written on the app/streaming thread, read on the GL thread */
  GMutex lock;
  gdouble gamma;
  gchar *colorimetry;
  GccYuvMatrix matrix;

  /* GL-thread-only */
  GstGLShader *shader;
  guint lut_tex;
  gdouble lut_gamma;            /* value the table was built for */
};

G_DEFINE_TYPE (GstGLGccGamma, gst_gl_gcc_gamma, GST_TYPE_GL_FILTER)

/* 256x1 table: R = gamma_table[Y] (gstgamma.c gst_gamma_calculate_tables). */
static const gchar *gamma_frag_body =
    "vec3 gcc_effect (vec3 yuv)\n"
    "{\n"
    "  float y = floor (TEX2D (lut, vec2 ((yuv.x + 0.5) / 256.0, 0.5)).r * 255.0\n"
    "      + 0.5);\n"
    "  return vec3 (y, yuv.y, yuv.z);\n"
    "}\n";

static void
gst_gl_gcc_gamma_upload (GstGLGccGamma * self, GstGLContext * context,
    gdouble gamma)
{
  guint8 data[256 * 4];

  if (self->lut_tex && self->lut_gamma == gamma)
    return;
  for (int n = 0; n < 256; n++) {
    gdouble val = pow (n / 255.0, 1.0 / gamma);
    val = 255.0 * val;
    data[n * 4] = (guint8) floor (val + 0.5);
    data[n * 4 + 1] = data[n * 4 + 2] = 0;
    data[n * 4 + 3] = 255;
  }
  gcc_lut_upload (context, &self->lut_tex, 256, 1, data);
  self->lut_gamma = gamma;
}

static gboolean
gst_gl_gcc_gamma_filter_texture (GstGLFilter * filter, GstGLMemory * in,
    GstGLMemory * out)
{
  GstGLGccGamma *self = GST_GL_GCC_GAMMA (filter);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  gdouble gamma;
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
    self->shader = gcc_yuv_build_shader (context, gamma_frag_body, &err);
    if (!self->shader) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("failed to compile gamma shader: %s", err ? err->message : "unknown"));
      g_clear_error (&err);
      return FALSE;
    }
  }

  g_mutex_lock (&self->lock);
  gamma = self->gamma;
  m = self->matrix;
  g_mutex_unlock (&self->lock);

  gst_gl_gcc_gamma_upload (self, context, gamma);
  gst_gl_shader_use (self->shader);
  gcc_yuv_set_matrix_uniforms (self->shader, &m, gamma == 1.0);
  gcc_lut_bind (context, self->shader, self->lut_tex);

  gst_gl_filter_render_to_target_with_shader (filter, in, out, self->shader);
  return TRUE;
}

static void
gst_gl_gcc_gamma_gl_stop (GstGLBaseFilter * base)
{
  GstGLGccGamma *self = GST_GL_GCC_GAMMA (base);

  if (self->lut_tex && base->context) {
    base->context->gl_vtable->DeleteTextures (1, &self->lut_tex);
    self->lut_tex = 0;
  }
  if (self->shader) {
    gst_object_unref (self->shader);
    self->shader = NULL;
  }
  GST_GL_BASE_FILTER_CLASS (gst_gl_gcc_gamma_parent_class)->gl_stop (base);
}

static void
gst_gl_gcc_gamma_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstGLGccGamma *self = GST_GL_GCC_GAMMA (object);

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_GAMMA:
      self->gamma = g_value_get_double (value);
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
gst_gl_gcc_gamma_get_property (GObject * object, guint prop_id,
    GValue * value, GParamSpec * pspec)
{
  GstGLGccGamma *self = GST_GL_GCC_GAMMA (object);

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_GAMMA:
      g_value_set_double (value, self->gamma);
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
gst_gl_gcc_gamma_finalize (GObject * object)
{
  GstGLGccGamma *self = GST_GL_GCC_GAMMA (object);

  g_free (self->colorimetry);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_gl_gcc_gamma_parent_class)->finalize (object);
}

static void
gst_gl_gcc_gamma_class_init (GstGLGccGammaClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  gobject_class->set_property = gst_gl_gcc_gamma_set_property;
  gobject_class->get_property = gst_gl_gcc_gamma_get_property;
  gobject_class->finalize = gst_gl_gcc_gamma_finalize;

  g_object_class_install_property (gobject_class, PROP_GAMMA,
      g_param_spec_double ("gamma", "Gamma", "gamma", 0.01, 10, 1,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_CONTROLLABLE));
  g_object_class_install_property (gobject_class, PROP_SOURCE_COLORIMETRY,
      g_param_spec_string ("source-colorimetry", "Source colorimetry",
          "Colorimetry of the clip's own YUV data (GstVideoColorimetry string "
          "or \"rgb\" for RGB sources): the matrix/range used to recover the "
          "decoder's Y code", GCC_DEFAULT_COLORIMETRY,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  gst_element_class_set_static_metadata (element_class,
      "Gamma (GPU)", "Filter/Effect/Video",
      "GStreamer gamma-compatible gamma correction on the GPU",
      "GPU Cine Studio");

  GST_GL_BASE_FILTER_CLASS (klass)->gl_stop = gst_gl_gcc_gamma_gl_stop;
  GST_GL_FILTER_CLASS (klass)->filter_texture =
      gst_gl_gcc_gamma_filter_texture;

  gst_gl_filter_add_rgba_pad_templates (GST_GL_FILTER_CLASS (klass));
}

static void
gst_gl_gcc_gamma_init (GstGLGccGamma * self)
{
  g_mutex_init (&self->lock);
  self->gamma = 1.0;
  self->colorimetry = g_strdup (GCC_DEFAULT_COLORIMETRY);
  gcc_yuv_matrix_from_string (self->colorimetry, &self->matrix);
}

gboolean
gst_gl_gamma_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_gl_gamma_debug, "gccgamma", 0,
      "GPU gamma");
  return gst_element_register (NULL, "gccgamma", GST_RANK_NONE,
      GST_TYPE_GL_GCC_GAMMA);
}
