/* GPU Cine Studio - "gccchroma": GPU port of frei0r's select0r (colour key)
 * followed by alpha0ps "Shrink hard" (the fringe erosion the app's CPU
 * colorkey chain applies).
 *
 * Formulas derived from frei0r select0r.c / alpha0ps.c 1.8.0
 * (Marko Cebokli, GPL-2.0-or-later); this project is GPL-3.0-or-later, so
 * the derivation is license compatible.
 *
 * select0r is ported in full (3 subspaces x 3 shapes x 5 edge modes x
 * 5 operations x invert) in one fragment shader, because the parameters
 * can be keyframed / changed live. alpha0ps is ported only as the app
 * configures it (operation=0.2857, shrink-grow-blur-amount=0.05, i.e.
 * shrink mode "hard", one pass): exposed as "fringe-shrink". The shader
 * recomputes the selection alpha for the 4 neighbours, so no second pass.
 * Same GL/shader-dialect boilerplate as gstglbrightcontrast.c.
 */

#include "gstglchroma.h"

#include <math.h>
#include <gst/gl/gstglfuncs.h>
#include <gst/gl/gstglshaderstrings.h>

GST_DEBUG_CATEGORY_STATIC (gst_gl_chroma_debug);
#define GST_CAT_DEFAULT gst_gl_chroma_debug

enum
{
  PROP_0,
  PROP_KEY_R,
  PROP_KEY_G,
  PROP_KEY_B,
  PROP_INVERT,
  PROP_DEL1,
  PROP_DEL2,
  PROP_DEL3,
  PROP_SLOPE,
  PROP_SUBSPACE,
  PROP_SHAPE,
  PROP_EDGE_MODE,
  PROP_OPERATION,
  PROP_FRINGE_SHRINK,
};

struct _GstGLChroma
{
  GstGLFilter parent;

  /* properties: written on the app/streaming thread, read on the GL thread */
  GMutex lock;
  gfloat key_r, key_g, key_b;
  gboolean invert;
  gdouble del1, del2, del3;
  gdouble slope;
  gdouble subspace, shape, edge_mode, operation;
  gboolean fringe_shrink;

  /* GL-thread-only */
  GstGLShader *shader;
};

G_DEFINE_TYPE (GstGLChroma, gst_gl_chroma, GST_TYPE_GL_FILTER)

static const gchar *chroma_frag_body =
    "uniform sampler2D tex;\n"
    "uniform vec2 u_size;\n"
    "uniform vec3 u_key;\n"
    "uniform vec3 u_idel;\n"
    "uniform float u_islp;\n"
    "uniform int u_subsp;\n"
    "uniform int u_shape;\n"
    "uniform int u_edge;\n"
    "uniform int u_op;\n"
    "uniform int u_invert;\n"
    "uniform int u_shrink;\n"
    "const float K32 = 0.8660254;\n"
    "const float IPI2 = 0.15915494;\n"
    "vec4 fetch (vec2 pix)\n"
    "{\n"
    "  return TEX2D (tex, (pix + 0.5) / u_size);\n"
    "}\n"
    "float dist (vec3 p)\n"
    "{\n"
    "  vec3 d;\n"
    "  if (u_subsp == 2) {\n"
    "    d.x = (0.5 - abs (abs (p.x - u_key.x) - 0.5)) * u_idel.x;\n"
    "    d.yz = (p.yz - u_key.yz) * u_idel.yz;\n"
    "  } else {\n"
    "    d = (p - u_key) * u_idel;\n"
    "  }\n"
    "  if (u_shape == 0) {\n"
    "    vec3 a = abs (d);\n"
    "    float r = max (a.x, max (a.y, a.z));\n"
    "    return r * r;\n"
    "  }\n"
    "  if (u_shape == 1)\n"
    "    return dot (d, d);\n"
    "  float r = abs (d.x) + abs (d.y) + abs (d.z);\n"
    "  return r * r;\n"
    "}\n"
    "float edgef (float a)\n"
    "{\n"
    "  if (u_edge == 0) return (a < 1.0) ? 1.0 : 0.0;\n"
    "  if (u_edge == 1) { a = a * a * a * a; return (a < 1.0) ? 1.0 - a : 0.0; }\n"
    "  if (u_edge == 2) { a = a * a; return (a < 1.0) ? 1.0 - a : 0.0; }\n"
    "  if (u_edge == 3) return (a < 1.0) ? 1.0 - a : 0.0;\n"
    "  a = (a < 1.0) ? 1.0 : 1.0 - u_islp * (a - 1.0);\n"
    "  return (a >= 0.0) ? a : 0.0;\n"
    "}\n"
    "float selA (vec4 s)\n"
    "{\n"
    "  vec3 c = floor (s.rgb * 255.0 + 0.5) * (1.0 / 256.0);\n"
    "  vec3 p = c;\n"
    "  if (u_subsp != 0) {\n"
    "    float a = c.r - 0.5 * c.g - 0.5 * c.b;\n"
    "    float b = K32 * (c.g - c.b);\n"
    "    float i = 0.3333 * (c.r + c.g + c.b);\n"
    "    if (u_subsp == 1)\n"
    "      p = vec3 (a, b, i);\n"
    "    else\n"
    "      p = vec3 ((a == 0.0 && b == 0.0) ? 0.0 : atan (b, a) * IPI2,\n"
    "          length (vec2 (a, b)), i);\n"
    "  }\n"
    "  float al = edgef (dist (p));\n"
    "  if (u_invert == 1) al = 1.0 - al;\n"
    "  float a2 = floor (al * 255.0);\n"
    "  float a1 = floor (s.a * 255.0 + 0.5);\n"
    "  if (u_op == 1) return max (a1, a2);\n"
    "  if (u_op == 2) return min (a1, a2);\n"
    "  if (u_op == 3) return min (a1 + a2, 255.0);\n"
    "  if (u_op == 4) return max (a1 - a2, 0.0);\n"
    "  return a2;\n"
    "}\n"
    "void main (void)\n"
    "{\n"
    "  vec2 pix = floor (v_texcoord * u_size);\n"
    "  vec4 src = fetch (pix);\n"
    "  float a = selA (src);\n"
    "  if (u_shrink == 1) {\n"
    "    if (pix.x < 0.5 || pix.y < 0.5 || pix.x > u_size.x - 1.5 ||\n"
    "        pix.y > u_size.y - 1.5) {\n"
    "      a = 0.0;\n"
    "    } else {\n"
    "      float c = a;\n"
    "      float n;\n"
    "      n = selA (fetch (pix + vec2 (-1.0, 0.0))); if (c > n) a = n;\n"
    "      n = selA (fetch (pix + vec2 (1.0, 0.0))); if (c > n) a = n;\n"
    "      n = selA (fetch (pix + vec2 (0.0, -1.0))); if (c > n) a = n;\n"
    "      n = selA (fetch (pix + vec2 (0.0, 1.0))); if (c > n) a = n;\n"
    "    }\n"
    "  }\n"
    "  fragColor = vec4 (src.rgb, a / 255.0);\n"
    "}\n";

static const gchar *chroma_vert_modern =
    "in vec4 a_position;\n"
    "in vec2 a_texcoord;\n"
    "out vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";
static const gchar *chroma_vert_legacy =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texcoord;\n"
    "varying vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";

static const gchar *chroma_frag_prologue_modern =
    "in vec2 v_texcoord;\n"
    "out vec4 fragColor;\n"
    "#define TEX2D texture\n";
static const gchar *chroma_frag_prologue_legacy =
    "varying vec2 v_texcoord;\n"
    "#define fragColor gl_FragColor\n"
    "#define TEX2D texture2D\n";

static GstGLShader *
gst_gl_chroma_build_shader (GstGLContext * context, GError ** error)
{
  GstGLSLVersion version;
  GstGLSLProfile profile;
  const gchar *vert_src, *frag_prologue, *version_line;
  gchar *frag, *vert;
  GstGLSLStage *vert_stage, *frag_stage;

  if (gst_gl_context_supports_glsl_profile_version (context,
          GST_GLSL_VERSION_150, GST_GLSL_PROFILE_CORE)) {
    version = GST_GLSL_VERSION_150;
    profile = GST_GLSL_PROFILE_CORE;
    version_line = "#version 150\n";
    vert_src = chroma_vert_modern;
    frag_prologue = chroma_frag_prologue_modern;
  } else {
    version = GST_GLSL_VERSION_120;
    profile = GST_GLSL_PROFILE_COMPATIBILITY;
    version_line = "#version 120\n";
    vert_src = chroma_vert_legacy;
    frag_prologue = chroma_frag_prologue_legacy;
  }

  vert = g_strconcat (version_line, vert_src, NULL);
  frag = g_strconcat (version_line, frag_prologue, chroma_frag_body, NULL);

  vert_stage = gst_glsl_stage_new_with_string (context, GL_VERTEX_SHADER,
      version, profile, vert);
  frag_stage = gst_glsl_stage_new_with_string (context, GL_FRAGMENT_SHADER,
      version, profile, frag);
  g_free (vert);
  g_free (frag);

  return gst_gl_shader_new_link_with_stages (context, error,
      vert_stage, frag_stage, NULL);
}

/* frei0r select0r maps a 0..1 double to an enum index this way */
static int
f0r_index (gdouble v, gfloat max)
{
  gfloat f = (gfloat) (0.0 + (gdouble) max * v);
  int i = (int) f;
  return CLAMP (i, 0, (int) max);
}

static gboolean
gst_gl_chroma_filter_texture (GstGLFilter * filter, GstGLMemory * in,
    GstGLMemory * out)
{
  GstGLChroma *self = GST_GL_CHROMA (filter);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  gfloat kr, kg, kb, d1, d2, d3, slp;
  gdouble subspace, shape, edge_mode, operation;
  gboolean invert, shrink;
  int subsp, shp, edge, op;
  gfloat idel[3], islp, key[3];

  /* Keyframed properties must be synced against the buffer actually being
   * rendered, on the GL thread - see the long note in gstglcurves.c. */
  /* Sync on the buffer's STREAM time (what GstBaseTransform / the CPU frei0r
   * chain use), not its raw PTS: in the GL timeline pipeline segment.start is
   * stream time + 80 ms, so a PTS-based sync samples keyframes 2 frames late. */
  {
    GstClockTime pts = GST_BUFFER_PTS (filter->inbuf);
    GstClockTime st = gst_segment_to_stream_time (
        &GST_BASE_TRANSFORM (filter)->segment, GST_FORMAT_TIME, pts);
    gst_object_sync_values (GST_OBJECT (self),
        GST_CLOCK_TIME_IS_VALID (st) ? st : pts);
  }

  if (!self->shader) {
    GError *err = NULL;
    self->shader = gst_gl_chroma_build_shader (context, &err);
    if (!self->shader) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("failed to compile chroma key shader: %s",
              err ? err->message : "unknown"));
      g_clear_error (&err);
      return FALSE;
    }
  }

  g_mutex_lock (&self->lock);
  kr = self->key_r;
  kg = self->key_g;
  kb = self->key_b;
  invert = self->invert;
  d1 = (gfloat) self->del1;
  d2 = (gfloat) self->del2;
  d3 = (gfloat) self->del3;
  slp = (gfloat) self->slope;
  subspace = self->subspace;
  shape = self->shape;
  edge_mode = self->edge_mode;
  operation = self->operation;
  shrink = self->fringe_shrink;
  g_mutex_unlock (&self->lock);

  subsp = f0r_index (subspace, 2.9999f);
  shp = f0r_index (shape, 2.9999f);
  edge = f0r_index (edge_mode, 4.9999f);
  op = f0r_index (operation, 4.9999f);

  idel[0] = d1 != 0 ? (gfloat) (1.0 / d1) : (gfloat) 1.0E6;
  idel[1] = d2 != 0 ? (gfloat) (1.0 / d2) : (gfloat) 1.0E6;
  idel[2] = d3 != 0 ? (gfloat) (1.0 / d3) : (gfloat) 1.0E6;
  islp = (slp > 0.000001) ? (gfloat) (0.2 / slp) : (gfloat) 200000.0;

  if (subsp == 0) {
    key[0] = kr;
    key[1] = kg;
    key[2] = kb;
  } else {
    const gfloat k32 = sqrtf (3.0) / 2.0;
    gfloat ka = kr - 0.5 * kg - 0.5 * kb;
    gfloat kb2 = k32 * (kg - kb);
    gfloat ki = 0.3333 * (kr + kg + kb);
    if (subsp == 1) {
      key[0] = ka;
      key[1] = kb2;
      key[2] = ki;
    } else {
      gfloat kh = atan2f (kb2, ka) * (gfloat) (0.5 / 3.14159265358979);
      gfloat kc = hypotf (ka, kb2);
      key[0] = kh;
      key[1] = kc;
      key[2] = ki;
    }
  }

  gst_gl_shader_use (self->shader);
  gst_gl_shader_set_uniform_2f (self->shader, "u_size",
      (gfloat) GST_VIDEO_INFO_WIDTH (&filter->in_info),
      (gfloat) GST_VIDEO_INFO_HEIGHT (&filter->in_info));
  gst_gl_shader_set_uniform_3f (self->shader, "u_key", key[0], key[1], key[2]);
  gst_gl_shader_set_uniform_3f (self->shader, "u_idel", idel[0], idel[1],
      idel[2]);
  gst_gl_shader_set_uniform_1f (self->shader, "u_islp", islp);
  gst_gl_shader_set_uniform_1i (self->shader, "u_subsp", subsp);
  gst_gl_shader_set_uniform_1i (self->shader, "u_shape", shp);
  gst_gl_shader_set_uniform_1i (self->shader, "u_edge", edge);
  gst_gl_shader_set_uniform_1i (self->shader, "u_op", op);
  gst_gl_shader_set_uniform_1i (self->shader, "u_invert", invert ? 1 : 0);
  gst_gl_shader_set_uniform_1i (self->shader, "u_shrink", shrink ? 1 : 0);

  gst_gl_filter_render_to_target_with_shader (filter, in, out, self->shader);
  return TRUE;
}

static void
gst_gl_chroma_gl_stop (GstGLBaseFilter * base)
{
  GstGLChroma *self = GST_GL_CHROMA (base);

  if (self->shader) {
    gst_object_unref (self->shader);
    self->shader = NULL;
  }

  GST_GL_BASE_FILTER_CLASS (gst_gl_chroma_parent_class)->gl_stop (base);
}

static void
gst_gl_chroma_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstGLChroma *self = GST_GL_CHROMA (object);

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_KEY_R:
      self->key_r = g_value_get_float (value);
      break;
    case PROP_KEY_G:
      self->key_g = g_value_get_float (value);
      break;
    case PROP_KEY_B:
      self->key_b = g_value_get_float (value);
      break;
    case PROP_INVERT:
      self->invert = g_value_get_boolean (value);
      break;
    case PROP_DEL1:
      self->del1 = g_value_get_double (value);
      break;
    case PROP_DEL2:
      self->del2 = g_value_get_double (value);
      break;
    case PROP_DEL3:
      self->del3 = g_value_get_double (value);
      break;
    case PROP_SLOPE:
      self->slope = g_value_get_double (value);
      break;
    case PROP_SUBSPACE:
      self->subspace = g_value_get_double (value);
      break;
    case PROP_SHAPE:
      self->shape = g_value_get_double (value);
      break;
    case PROP_EDGE_MODE:
      self->edge_mode = g_value_get_double (value);
      break;
    case PROP_OPERATION:
      self->operation = g_value_get_double (value);
      break;
    case PROP_FRINGE_SHRINK:
      self->fringe_shrink = g_value_get_boolean (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_chroma_get_property (GObject * object, guint prop_id,
    GValue * value, GParamSpec * pspec)
{
  GstGLChroma *self = GST_GL_CHROMA (object);

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_KEY_R:
      g_value_set_float (value, self->key_r);
      break;
    case PROP_KEY_G:
      g_value_set_float (value, self->key_g);
      break;
    case PROP_KEY_B:
      g_value_set_float (value, self->key_b);
      break;
    case PROP_INVERT:
      g_value_set_boolean (value, self->invert);
      break;
    case PROP_DEL1:
      g_value_set_double (value, self->del1);
      break;
    case PROP_DEL2:
      g_value_set_double (value, self->del2);
      break;
    case PROP_DEL3:
      g_value_set_double (value, self->del3);
      break;
    case PROP_SLOPE:
      g_value_set_double (value, self->slope);
      break;
    case PROP_SUBSPACE:
      g_value_set_double (value, self->subspace);
      break;
    case PROP_SHAPE:
      g_value_set_double (value, self->shape);
      break;
    case PROP_EDGE_MODE:
      g_value_set_double (value, self->edge_mode);
      break;
    case PROP_OPERATION:
      g_value_set_double (value, self->operation);
      break;
    case PROP_FRINGE_SHRINK:
      g_value_set_boolean (value, self->fringe_shrink);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_chroma_finalize (GObject * object)
{
  GstGLChroma *self = GST_GL_CHROMA (object);

  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_gl_chroma_parent_class)->finalize (object);
}

#define CHROMA_FLAGS (G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | \
    GST_PARAM_CONTROLLABLE)

static void
install_color (GObjectClass * gc, guint id, const gchar * name,
    const gchar * nick, gfloat def)
{
  g_object_class_install_property (gc, id,
      g_param_spec_float (name, nick, nick, 0.0, 1.0, def, CHROMA_FLAGS));
}

static void
install_dbl (GObjectClass * gc, guint id, const gchar * name,
    const gchar * nick, const gchar * blurb)
{
  g_object_class_install_property (gc, id,
      g_param_spec_double (name, nick, blurb, 0.0, 1.0, id == PROP_SLOPE
          || id >= PROP_SUBSPACE ? 0.0 : 0.2, CHROMA_FLAGS));
}

static void
gst_gl_chroma_class_init (GstGLChromaClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  gobject_class->set_property = gst_gl_chroma_set_property;
  gobject_class->get_property = gst_gl_chroma_get_property;
  gobject_class->finalize = gst_gl_chroma_finalize;

  /* names/types/ranges identical to the frei0r select0r wrapper */
  install_color (gobject_class, PROP_KEY_R, "color-to-select-r",
      "Color to select R", 0.0);
  install_color (gobject_class, PROP_KEY_G, "color-to-select-g",
      "Color to select G", 0.8);
  install_color (gobject_class, PROP_KEY_B, "color-to-select-b",
      "Color to select B", 0.0);
  g_object_class_install_property (gobject_class, PROP_INVERT,
      g_param_spec_boolean ("invert-selection", "Invert selection",
          "Invert the selection", FALSE, CHROMA_FLAGS));
  install_dbl (gobject_class, PROP_DEL1, "delta-r---a---hue",
      "Delta R / A / Hue", "Delta R / A / Hue");
  install_dbl (gobject_class, PROP_DEL2, "delta-g---b---chroma",
      "Delta G / B / Chroma", "Delta G / B / Chroma");
  install_dbl (gobject_class, PROP_DEL3, "delta-b---i---i",
      "Delta B / I / I", "Delta B / I / I");
  install_dbl (gobject_class, PROP_SLOPE, "slope", "Slope",
      "Slope for edge mode 'slope'");
  install_dbl (gobject_class, PROP_SUBSPACE, "selection-subspace",
      "Selection subspace", "0=RGB 1=ABI 2=HCI");
  install_dbl (gobject_class, PROP_SHAPE, "subspace-shape",
      "Subspace shape", "0=box 1=ellipsoid 2=octahedron");
  install_dbl (gobject_class, PROP_EDGE_MODE, "edge-mode", "Edge mode",
      "0=hard 1=fat 2=normal 3=skinny 4=slope");
  install_dbl (gobject_class, PROP_OPERATION, "operation", "Operation",
      "0=write 1=max 2=min 3=add 4=subtract (with input alpha)");
  g_object_class_install_property (gobject_class, PROP_FRINGE_SHRINK,
      g_param_spec_boolean ("fringe-shrink", "Fringe shrink",
          "Erode the opaque alpha region by one pixel (frei0r alpha0ps "
          "Shrink hard, amount 0.05), as the CPU colorkey chain does",
          TRUE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  gst_element_class_set_static_metadata (element_class,
      "Chroma Key (GPU)", "Filter/Effect/Video",
      "frei0r select0r + alpha0ps compatible colour key on the GPU",
      "GPU Cine Studio");

  GST_GL_BASE_FILTER_CLASS (klass)->gl_stop = gst_gl_chroma_gl_stop;
  GST_GL_FILTER_CLASS (klass)->filter_texture = gst_gl_chroma_filter_texture;

  gst_gl_filter_add_rgba_pad_templates (GST_GL_FILTER_CLASS (klass));
}

static void
gst_gl_chroma_init (GstGLChroma * self)
{
  g_mutex_init (&self->lock);
  self->key_r = 0.0;
  self->key_g = 0.8;
  self->key_b = 0.0;
  self->invert = FALSE;
  self->del1 = self->del2 = self->del3 = 0.2;
  self->slope = 0.0;
  self->subspace = self->shape = self->edge_mode = self->operation = 0.0;
  self->fringe_shrink = TRUE;
}

gboolean
gst_gl_chroma_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_gl_chroma_debug, "gccchroma", 0,
      "GPU chroma key");
  return gst_element_register (NULL, "gccchroma", GST_RANK_NONE,
      GST_TYPE_GL_CHROMA);
}

#ifdef GCCCHROMA_BUILD_STANDALONE_PLUGIN
static gboolean
plugin_init (GstPlugin * plugin)
{
  GST_DEBUG_CATEGORY_INIT (gst_gl_chroma_debug, "gccchroma", 0,
      "GPU chroma key");
  return gst_element_register (plugin, "gccchroma", GST_RANK_NONE,
      GST_TYPE_GL_CHROMA);
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR, GST_VERSION_MINOR, gccchroma,
    "GPU Cine Studio Chroma Key", plugin_init, "1.0", "LGPL", "gpu-cine-studio",
    "https://example.invalid")
#endif
