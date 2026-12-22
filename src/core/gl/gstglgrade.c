/* GPU Cine Studio - "gccgrade": one colour-grade "corrector" node on the GPU.
 *
 * A GstGLFilter (RGBA GLMemory in and out). Properties, defaults and the
 * exact maths are shared with the CPU twin "gcsgrade" (gstcsgrade.c) through
 * gstgradecommon.h - read the formulas there; the GLSL below is the same
 * float expressions in the same order as gcc_grade_channel().
 *
 * Shader plumbing (dialect selection: GLSL 150 core / GLSL ES 100 / 120
 * compatibility, the "tex" unit, GL-thread keyframe sync in stream time) is
 * the one gstglwipe.c / gstglcurves.c already use. The curve table is a
 * 256x1 RGBA8 texture on unit 0 (RGBA8: no float texture needed, so GLES2
 * works too), sampled with the same half-texel mapping as gcccurves.
 *
 * Neutral parameters with an identity curve set: the input texel is written
 * back unchanged.
 */

#include "gstglgrade.h"
#include "gstgradecommon.h"

#include <gst/gl/gstglfuncs.h>
#include <gst/gl/gstglshaderstrings.h>

GST_DEBUG_CATEGORY_STATIC (gst_gl_grade_debug);
#define GST_CAT_DEFAULT gst_gl_grade_debug

struct _GstGLGrade
{
  GstGLFilter parent;

  /* written on the app/streaming thread, read on the GL thread */
  GMutex lock;
  GccGradeParams params;
  guint8 table[CURVE_TABLE_SIZE * 4];
  gboolean table_identity;
  gboolean table_dirty;

  /* GL-thread-only */
  GstGLShader *shader;
  guint curve_tex;
};

G_DEFINE_TYPE (GstGLGrade, gst_gl_grade, GST_TYPE_GL_FILTER)

static const gchar *grade_frag_body =
    "uniform sampler2D tex;\n"
    "uniform sampler2D curves;\n"
    "uniform float neutral;\n"
    "uniform float usecurves;\n"
    "uniform vec3 wb;\n"
    "uniform vec3 lift;\n"
    "uniform vec3 gain;\n"
    "uniform vec3 power;\n"
    "uniform vec3 usepow;\n"
    "uniform vec3 offs;\n"
    "uniform float contrast;\n"
    "uniform float pivot;\n"
    "uniform float saturation;\n"
    GCC_GRADE_GLSL
    "void main (void)\n"
    "{\n"
    "  vec4 src = TEX2D (tex, v_texcoord);\n"
    "  if (neutral > 0.5) {\n"
    "    fragColor = src;\n"
    "    return;\n"
    "  }\n"
    "  vec3 y = src.rgb * wb;\n"                         /* 1 white balance */
    "  y = lift + y * (vec3 (1.0) - lift);\n"            /* 2 lift */
    "  y = y * gain;\n"                                  /* 3 gain */
    "  y = max (y, vec3 (0.0));\n"                       /* 4 gamma */
    "  y = mix (y, pow (y, power), usepow);\n"
    "  y = y + offs;\n"                                  /* 5 offset */
    "  y = (y - vec3 (pivot)) * contrast + vec3 (pivot);\n" /* 6 contrast */
    "  y = gcc_grade_mid (y, src.rgb);\n"                /* 7-9 */
    "  float l = dot (y, vec3 (0.2126, 0.7152, 0.0722));\n" /* 10 saturation */
    "  y = vec3 (l) + (y - vec3 (l)) * saturation;\n"
    "  if (gp_useboost > 0.5) y = gcc_grade_boost (y);\n"  /* 11 color boost */
    "  vec3 yc = y;\n"
    "  y = clamp (y, 0.0, 1.0);\n"                       /* 12 clamp, curves */
    "  if (usecurves > 0.5) {\n"
    "    vec3 u = (y * 255.0 + 0.5) / 256.0;\n"
    "    y = vec3 (TEX2D (curves, vec2 (u.r, 0.5)).r,\n"
    "              TEX2D (curves, vec2 (u.g, 0.5)).g,\n"
    "              TEX2D (curves, vec2 (u.b, 0.5)).b);\n"
    "    if (gp_useluma > 0.5) y = gcc_grade_lumacurve (curves, 0.5, y);\n"
    "  }\n"
    "  if (gp_useclip > 0.5) y = gcc_grade_clip (y, yc);\n"
    "  fragColor = vec4 (y, src.a);\n"
    "}\n";

static const gchar *grade_vert_modern =
    "in vec4 a_position;\n"
    "in vec2 a_texcoord;\n"
    "out vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";
static const gchar *grade_vert_legacy =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texcoord;\n"
    "varying vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";
static const gchar *grade_frag_prologue_modern =
    "in vec2 v_texcoord;\n"
    "out vec4 fragColor;\n"
    "#define TEX2D texture\n";
static const gchar *grade_frag_prologue_legacy =
    "varying vec2 v_texcoord;\n"
    "#define fragColor gl_FragColor\n"
    "#define TEX2D texture2D\n";

/* Same three dialects as gstglwipe.c's gst_gl_wipe_build_shader(). */
static GstGLShader *
gst_gl_grade_build_shader (GstGLContext * context, GError ** error)
{
  GstGLSLVersion version;
  GstGLSLProfile profile;
  const gchar *vert_src, *frag_prologue, *version_line;
  const gchar *frag_precision = "";
  gchar *frag, *vert;
  GstGLSLStage *vert_stage, *frag_stage;

  if (gst_gl_context_supports_glsl_profile_version (context,
          GST_GLSL_VERSION_150, GST_GLSL_PROFILE_CORE)) {
    version = GST_GLSL_VERSION_150;
    profile = GST_GLSL_PROFILE_CORE;
    version_line = "#version 150\n";
    vert_src = grade_vert_modern;
    frag_prologue = grade_frag_prologue_modern;
  } else if (gst_gl_context_check_gl_version (context, GST_GL_API_GLES2, 2, 0)
      && !gst_gl_context_check_gl_version (context, GST_GL_API_OPENGL, 2, 0)) {
    version = GST_GLSL_VERSION_100;
    profile = GST_GLSL_PROFILE_ES;
    version_line = "#version 100\n";
    frag_precision = "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
        "precision highp float;\n"
        "#else\n" "precision mediump float;\n" "#endif\n";
    vert_src = grade_vert_legacy;
    frag_prologue = grade_frag_prologue_legacy;
  } else {
    version = GST_GLSL_VERSION_120;
    profile = GST_GLSL_PROFILE_COMPATIBILITY;
    version_line = "#version 120\n";
    vert_src = grade_vert_legacy;
    frag_prologue = grade_frag_prologue_legacy;
  }

  vert = g_strconcat (version_line, vert_src, NULL);
  frag = g_strconcat (version_line, frag_precision, frag_prologue,
      grade_frag_body, NULL);

  vert_stage = gst_glsl_stage_new_with_string (context, GL_VERTEX_SHADER,
      version, profile, vert);
  frag_stage = gst_glsl_stage_new_with_string (context, GL_FRAGMENT_SHADER,
      version, profile, frag);
  g_free (vert);
  g_free (frag);

  return gst_gl_shader_new_link_with_stages (context, error,
      vert_stage, frag_stage, NULL);
}

static void
gst_gl_grade_upload_table (GstGLGrade * self, GstGLContext * context)
{
  const GstGLFuncs *gl = context->gl_vtable;
  guint8 data[CURVE_TABLE_SIZE * 4];

  g_mutex_lock (&self->lock);
  if (!self->table_dirty && self->curve_tex) {
    g_mutex_unlock (&self->lock);
    return;
  }
  self->table_dirty = FALSE;
  memcpy (data, self->table, sizeof (data));
  g_mutex_unlock (&self->lock);

  if (!self->curve_tex)
    gl->GenTextures (1, &self->curve_tex);
  gl->ActiveTexture (GL_TEXTURE0);
  gl->BindTexture (GL_TEXTURE_2D, self->curve_tex);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  gl->PixelStorei (GL_UNPACK_ALIGNMENT, 4);
  gl->TexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, CURVE_TABLE_SIZE, 1, 0, GL_RGBA,
      GL_UNSIGNED_BYTE, data);
}

static gboolean
gst_gl_grade_filter_texture (GstGLFilter * filter, GstGLMemory * in,
    GstGLMemory * out)
{
  GstGLGrade *self = GST_GL_GRADE (filter);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  const GstGLFuncs *gl = context->gl_vtable;
  GccGradeConsts k;
  gboolean use_curves;

  /* Keyframed properties: synced against the buffer being rendered, on the
   * GL thread, in STREAM time (see gstglcurves.c for why). */
  {
    GstClockTime pts = GST_BUFFER_PTS (filter->inbuf);
    GstClockTime st = gst_segment_to_stream_time (
        &GST_BASE_TRANSFORM (filter)->segment, GST_FORMAT_TIME, pts);
    gst_object_sync_values (GST_OBJECT (self),
        GST_CLOCK_TIME_IS_VALID (st) ? st : pts);
  }

  if (!self->shader) {
    GError *err = NULL;
    self->shader = gst_gl_grade_build_shader (context, &err);
    if (!self->shader) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("failed to compile grade shader: %s",
              err ? err->message : "unknown"));
      g_clear_error (&err);
      return FALSE;
    }
  }

  gst_gl_grade_upload_table (self, context);

  g_mutex_lock (&self->lock);
  gcc_grade_derive (&self->params, self->table, &k);
  use_curves = !self->table_identity;
  g_mutex_unlock (&self->lock);

  gst_gl_shader_use (self->shader);
  gl->ActiveTexture (GL_TEXTURE0);
  gl->BindTexture (GL_TEXTURE_2D, self->curve_tex);
  gst_gl_shader_set_uniform_1i (self->shader, "curves", 0);
  gst_gl_shader_set_uniform_1f (self->shader, "neutral",
      (k.neutral && !use_curves) ? 1.0f : 0.0f);
  gst_gl_shader_set_uniform_1f (self->shader, "usecurves",
      use_curves ? 1.0f : 0.0f);
  gst_gl_shader_set_uniform_3fv (self->shader, "wb", 1, k.wb);
  gst_gl_shader_set_uniform_3fv (self->shader, "lift", 1, k.lift);
  gst_gl_shader_set_uniform_3fv (self->shader, "gain", 1, k.gain);
  gst_gl_shader_set_uniform_3fv (self->shader, "power", 1, k.power);
  gst_gl_shader_set_uniform_3fv (self->shader, "usepow", 1, k.use_pow);
  gst_gl_shader_set_uniform_3fv (self->shader, "offs", 1, k.offset);
  gst_gl_shader_set_uniform_1f (self->shader, "contrast", k.contrast);
  gst_gl_shader_set_uniform_1f (self->shader, "pivot", k.pivot);
  gst_gl_shader_set_uniform_1f (self->shader, "saturation", k.saturation);
  gcc_grade_set_uniforms (self->shader, &k);

  gst_gl_filter_render_to_target_with_shader (filter, in, out, self->shader);
  return TRUE;
}

static void
gst_gl_grade_gl_stop (GstGLBaseFilter * base)
{
  GstGLGrade *self = GST_GL_GRADE (base);
  const GstGLFuncs *gl = base->context ? base->context->gl_vtable : NULL;

  if (self->curve_tex && gl) {
    gl->DeleteTextures (1, &self->curve_tex);
    self->curve_tex = 0;
  }
  if (self->shader) {
    gst_object_unref (self->shader);
    self->shader = NULL;
  }
  g_mutex_lock (&self->lock);
  self->table_dirty = TRUE;
  g_mutex_unlock (&self->lock);

  GST_GL_BASE_FILTER_CLASS (gst_gl_grade_parent_class)->gl_stop (base);
}

static void
gst_gl_grade_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstGLGrade *self = GST_GL_GRADE (object);
  gboolean curves = FALSE;

  g_mutex_lock (&self->lock);
  if (!gcc_grade_set_property (&self->params, prop_id, value, &curves))
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  if (curves) {
    self->table_identity =
        gcc_grade_build_curve_table (&self->params, self->table);
    self->table_dirty = TRUE;
  }
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_grade_get_property (GObject * object, guint prop_id,
    GValue * value, GParamSpec * pspec)
{
  GstGLGrade *self = GST_GL_GRADE (object);

  g_mutex_lock (&self->lock);
  if (!gcc_grade_get_property (&self->params, prop_id, value))
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_grade_finalize (GObject * object)
{
  GstGLGrade *self = GST_GL_GRADE (object);

  gcc_grade_params_clear (&self->params);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_gl_grade_parent_class)->finalize (object);
}

static void
gst_gl_grade_class_init (GstGLGradeClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  gobject_class->set_property = gst_gl_grade_set_property;
  gobject_class->get_property = gst_gl_grade_get_property;
  gobject_class->finalize = gst_gl_grade_finalize;

  gcc_grade_install_properties (gobject_class);

  gst_element_class_set_static_metadata (element_class,
      "Colour grade corrector (GPU)", "Filter/Effect/Video",
      "Lift/gamma/gain/offset, contrast, saturation, white balance and "
      "curves on the GPU (one colour-grade node)", "GPU Cine Studio");

  GST_GL_BASE_FILTER_CLASS (klass)->gl_stop = gst_gl_grade_gl_stop;
  GST_GL_FILTER_CLASS (klass)->filter_texture = gst_gl_grade_filter_texture;

  gst_gl_filter_add_rgba_pad_templates (GST_GL_FILTER_CLASS (klass));
}

static void
gst_gl_grade_init (GstGLGrade * self)
{
  g_mutex_init (&self->lock);
  gcc_grade_params_init (&self->params);
  self->table_identity =
      gcc_grade_build_curve_table (&self->params, self->table);
  self->table_dirty = TRUE;
}

gboolean
gst_gl_grade_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_gl_grade_debug, "gccgrade", 0,
      "GPU colour grade corrector");
  return gst_element_register (NULL, "gccgrade", GST_RANK_NONE,
      GST_TYPE_GL_GRADE);
}
