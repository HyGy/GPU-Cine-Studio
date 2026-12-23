/* GPU Cine Studio - "gccunpremult": premultiplied RGBA -> straight RGBA.
 *
 * glvideomixer over a transparent background leaves rgb multiplied by alpha.
 * A nested timeline's canvas goes into another glvideomixer, which expects
 * straight alpha: without this the edges would be darkened twice.
 *
 *   rgb' = min (rgb / a, 1) ; a' = a ; a == 0 -> all 0
 */

#include "gstglunpremultiply.h"
#include <gst/gl/gstglfuncs.h>

struct _GstGLGccUnpremult
{
  GstGLFilter parent;
  GstGLShader *shader;          /* GL thread only */
};

G_DEFINE_TYPE (GstGLGccUnpremult, gst_gl_gcc_unpremult, GST_TYPE_GL_FILTER)

/* Both stages in the same GLSL version: Mesa does not link a mix. */
static const gchar *vert_modern =
    "in vec4 a_position;\n"
    "in vec2 a_texcoord;\n"
    "out vec2 v_texcoord;\n"
    "void main () { gl_Position = a_position; v_texcoord = a_texcoord; }\n";
static const gchar *frag_modern =
    "in vec2 v_texcoord;\n"
    "out vec4 frag_color;\n"
    "uniform sampler2D tex;\n"
    "void main ()\n"
    "{\n"
    "  vec4 c = texture (tex, v_texcoord);\n"
    "  frag_color = c.a > 0.0 ? vec4 (min (c.rgb / c.a, 1.0), c.a) : vec4 (0.0);\n"
    "}\n";
static const gchar *vert_legacy =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texcoord;\n"
    "varying vec2 v_texcoord;\n"
    "void main () { gl_Position = a_position; v_texcoord = a_texcoord; }\n";
static const gchar *frag_legacy =
    "varying vec2 v_texcoord;\n"
    "uniform sampler2D tex;\n"
    "void main ()\n"
    "{\n"
    "  vec4 c = texture2D (tex, v_texcoord);\n"
    "  gl_FragColor = c.a > 0.0 ? vec4 (min (c.rgb / c.a, 1.0), c.a) : vec4 (0.0);\n"
    "}\n";

static GstGLShader *
build_shader (GstGLContext * context, GError ** error)
{
  gboolean modern = gst_gl_context_supports_glsl_profile_version (context,
      GST_GLSL_VERSION_150, GST_GLSL_PROFILE_CORE);
  GstGLSLVersion version = modern ? GST_GLSL_VERSION_150 : GST_GLSL_VERSION_120;
  GstGLSLProfile profile =
      modern ? GST_GLSL_PROFILE_CORE : GST_GLSL_PROFILE_COMPATIBILITY;
  const gchar *line = modern ? "#version 150\n" : "#version 120\n";
  gchar *vert = g_strconcat (line, modern ? vert_modern : vert_legacy, NULL);
  gchar *frag = g_strconcat (line, modern ? frag_modern : frag_legacy, NULL);
  GstGLSLStage *v = gst_glsl_stage_new_with_string (context, GL_VERTEX_SHADER,
      version, profile, vert);
  GstGLSLStage *f = gst_glsl_stage_new_with_string (context, GL_FRAGMENT_SHADER,
      version, profile, frag);

  g_free (vert);
  g_free (frag);
  return gst_gl_shader_new_link_with_stages (context, error, v, f, NULL);
}

static gboolean
gst_gl_gcc_unpremult_filter_texture (GstGLFilter * filter, GstGLMemory * in,
    GstGLMemory * out)
{
  GstGLGccUnpremult *self = GST_GL_GCC_UNPREMULT (filter);

  if (!self->shader) {
    GError *err = NULL;
    self->shader = build_shader (GST_GL_BASE_FILTER (filter)->context, &err);
    if (!self->shader) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("failed to compile unpremultiply shader: %s",
              err ? err->message : "unknown"));
      g_clear_error (&err);
      return FALSE;
    }
  }
  gst_gl_filter_render_to_target_with_shader (filter, in, out, self->shader);
  return TRUE;
}

static void
gst_gl_gcc_unpremult_gl_stop (GstGLBaseFilter * base)
{
  gst_clear_object (&GST_GL_GCC_UNPREMULT (base)->shader);
  GST_GL_BASE_FILTER_CLASS (gst_gl_gcc_unpremult_parent_class)->gl_stop (base);
}

static void
gst_gl_gcc_unpremult_class_init (GstGLGccUnpremultClass * klass)
{
  gst_element_class_set_static_metadata (GST_ELEMENT_CLASS (klass),
      "Unpremultiply (GPU)", "Filter/Effect/Video",
      "Premultiplied to straight alpha on the GPU", "GPU Cine Studio");
  GST_GL_BASE_FILTER_CLASS (klass)->gl_stop = gst_gl_gcc_unpremult_gl_stop;
  GST_GL_FILTER_CLASS (klass)->filter_texture =
      gst_gl_gcc_unpremult_filter_texture;
  gst_gl_filter_add_rgba_pad_templates (GST_GL_FILTER_CLASS (klass));
}

static void
gst_gl_gcc_unpremult_init (GstGLGccUnpremult * self)
{
}

gboolean
gst_gl_unpremultiply_register (void)
{
  return gst_element_register (NULL, "gccunpremult", GST_RANK_NONE,
      GST_TYPE_GL_GCC_UNPREMULT);
}
