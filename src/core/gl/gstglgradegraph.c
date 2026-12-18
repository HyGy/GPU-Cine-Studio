/* GPU Cine Studio - "gccgradegraph": a clip's whole colour grade (node
 * graph: correctors, 3D LUTs, parallel and layer mixers) on the GPU.
 *
 * A GstGLFilter (RGBA GLMemory in and out) with one string property,
 * "graph". What a graph means (pseudo nodes src/out, serial chain without
 * "links", passthrough rules, blend formulas, the op plan) is defined and
 * built in gstgradegraphcommon.h, shared with the CPU twin "gcsgradegraph"
 * (src/core/cpu/gstcsgradegraph.c).
 *
 * Rendering: one pass per op of the plan, all with ONE "uber" shader that
 * switches on a uniform (corrector / LUT / weighted sum / layer / copy), so
 * there is a single program and GstGLFilter's attribute bookkeeping (it
 * resolves a_position/a_texcoord once) stays valid. Intermediate results are
 * RGBA16 textures (RGBA8 where the context cannot render to RGBA16) from a
 * GstGLBufferPool sized like the output, acquired per
 * pass and released as soon as the last op that reads them has been drawn
 * (texture reuse); the last op draws straight into the output texture. A
 * typical graph therefore costs one pass per active corrector/LUT node plus
 * one per mixer (per GG_MAX_IN inputs); passthrough nodes cost nothing.
 *
 * Texture units: 0 = curve table (256 x rows RGBA8, one row per corrector
 * with curves), 1 = op input 0 ("tex", bound by GstGLFilter), 2 = the 3D LUT,
 * 3..7 = op inputs 1..5. Shader dialects as gstglgrade.c / gstglwipe.c
 * (GLSL 150 core / GLSL ES 100 / 120 compatibility). The corrector maths is
 * the same GLSL as gccgrade's (gstgradecommon.h), the LUT lookup the same as
 * gcclut3d's (GL_TEXTURE_3D, RGB16F, GL_LINEAR at the half-texel scaled
 * coordinate - gstlut3dcommon.h). 3D textures need desktop GL (gst's GL
 * function table has no glTexImage3D for GLES): on a GLES context a LUT op
 * passes its input through and the element logs it once.
 *
 * Thread safety: "graph" is parsed into an immutable, reference-counted plan
 * on the thread that sets it (only when the string changes) and swapped in
 * under the lock; the GL thread takes a reference per frame and (re)uploads
 * the curve table / LUT textures only when the plan it rendered last was a
 * different one. LUT textures are cached per parsed LUT (shared with the
 * plan), so a slider drag on a corrector never re-uploads a LUT.
 */

#include "gstglgradegraph.h"
#include "gstgradegraphcommon.h"

#include <gst/gl/gstglfuncs.h>
#include <gst/gl/gstglshaderstrings.h>

GST_DEBUG_CATEGORY_STATIC (gst_gl_grade_graph_debug);
#define GST_CAT_DEFAULT gst_gl_grade_graph_debug

enum
{
  PROP_0,
  PROP_GRAPH,
  PROP_NODE_THUMBS,
  PROP_NODE_THUMB_WIDTH,
};

typedef struct
{
  GccLut3D *lut;                /* owned ref */
  guint tex;
} GlLut;

struct _GstGLGradeGraph
{
  GstGLFilter parent;

  /* written on the app/streaming thread, read on the GL thread */
  GMutex lock;
  gchar *graph_str;
  GgGraph *graph;
  gchar *last_warning;
  guint graph_gen;              /* ++ per new graph (thumbnail refresh) */
  gboolean node_thumbs;
  gint node_thumb_width;

  /* GL-thread-only */
  GstGLShader *shader;
  gboolean have_lut_shader;
  GgGraph *gl_graph;            /* plan whose textures are uploaded (ref) */
  guint curve_tex;
  GArray *luts;                 /* GlLut */
  gboolean lut_unsupported_logged;
  gboolean shallow_logged;
  GstBufferPool *pool;
  gint pool_w, pool_h;
  GgThumbClock thumb_clock;
  GstBufferPool *atlas_pool;
  gint atlas_w, atlas_h;
};

G_DEFINE_TYPE (GstGLGradeGraph, gst_gl_grade_graph, GST_TYPE_GL_FILTER)

/* op uniform values */
#define OPV_CORRECTOR 0.0f
#define OPV_LUT 1.0f
#define OPV_SUM 2.0f
#define OPV_LAYER 3.0f
#define OPV_COPY 4.0f

static const gchar *graph_frag_body =
    "uniform sampler2D tex;\n"
    "uniform sampler2D curves;\n"
    "uniform sampler2D in1;\n"
    "uniform sampler2D in2;\n"
    "uniform sampler2D in3;\n"
    "uniform sampler2D in4;\n"
    "uniform sampler2D in5;\n"
    "#ifdef HAVE_LUT\n"
    "uniform SAMPLER3D lut;\n"
    "#endif\n"
    "uniform float op;\n"
    "uniform float nin;\n"
    "uniform float w[6];\n"
    "uniform float mode;\n"
    "uniform float opacity;\n"
    /* corrector (gccgrade's uniforms) */
    "uniform float usecurves;\n"
    "uniform float curvev;\n"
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
    /* lut (gcclut3d's uniforms) */
    "uniform float lutok;\n"
    "uniform float lut_size;\n"
    "uniform float intensity;\n"
    "uniform vec3 domain_min;\n"
    "uniform vec3 domain_max;\n"
    "\n"
    /* corrector: exactly gccgrade's expression sequence */
    "vec3 gg_corrector (vec3 src)\n"
    "{\n"
    "  vec3 y = src * wb;\n"
    "  y = lift + y * (vec3 (1.0) - lift);\n"
    "  y = y * gain;\n"
    "  y = max (y, vec3 (0.0));\n"
    "  y = mix (y, pow (y, power), usepow);\n"
    "  y = y + offs;\n"
    "  y = (y - vec3 (pivot)) * contrast + vec3 (pivot);\n"
    "  y = gcc_grade_mid (y, src);\n"
    "  float l = dot (y, vec3 (0.2126, 0.7152, 0.0722));\n"
    "  y = vec3 (l) + (y - vec3 (l)) * saturation;\n"
    "  if (gp_useboost > 0.5) y = gcc_grade_boost (y);\n"
    "  y = clamp (y, 0.0, 1.0);\n"
    "  if (usecurves > 0.5) {\n"
    "    vec3 u = (y * 255.0 + 0.5) / 256.0;\n"
    "    y = vec3 (TEX2D (curves, vec2 (u.r, curvev)).r,\n"
    "              TEX2D (curves, vec2 (u.g, curvev)).g,\n"
    "              TEX2D (curves, vec2 (u.b, curvev)).b);\n"
    "  }\n"
    "  return y;\n"
    "}\n"
    /* blend modes: the C twin and the formulas are in gstgradegraphcommon.h */
    "float gg_lum (vec3 c)\n"
    "{\n"
    "  return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;\n"
    "}\n"
    "vec3 gg_clipcolor (vec3 c)\n"
    "{\n"
    "  float l = gg_lum (c);\n"
    "  float n = min (min (c.r, c.g), c.b);\n"
    "  float x = max (max (c.r, c.g), c.b);\n"
    "  if (n < 0.0 && l - n > 1e-6) {\n"
    "    float q = l / (l - n);\n"
    "    c = vec3 (l) + (c - vec3 (l)) * q;\n"
    "  }\n"
    "  if (x > 1.0 && x - l > 1e-6) {\n"
    "    float q = (1.0 - l) / (x - l);\n"
    "    c = vec3 (l) + (c - vec3 (l)) * q;\n"
    "  }\n"
    "  return c;\n"
    "}\n"
    "vec3 gg_setlum (vec3 c, float l)\n"
    "{\n"
    "  float d = l - gg_lum (c);\n"
    "  return gg_clipcolor (c + vec3 (d));\n"
    "}\n"
    "float gg_blend1 (float b, float s)\n"
    "{\n"
    "  if (mode < 0.5) return s;\n"                                  /* normal */
    "  if (mode < 1.5) return min (b + s, 1.0);\n"                   /* add */
    "  if (mode < 2.5) return max (b - s, 0.0);\n"                   /* subtract */
    "  if (mode < 3.5) return b * s;\n"                              /* multiply */
    "  if (mode < 4.5) return 1.0 - (1.0 - b) * (1.0 - s);\n"        /* screen */
    "  if (mode < 5.5) return b <= 0.5 ? 2.0 * b * s\n"              /* overlay */
    "                         : 1.0 - 2.0 * (1.0 - b) * (1.0 - s);\n"
    "  if (mode < 6.5) {\n"                                          /* softlight */
    "    if (s <= 0.5) return b - (1.0 - 2.0 * s) * b * (1.0 - b);\n"
    "    float d = b <= 0.25 ? ((16.0 * b - 12.0) * b + 4.0) * b : sqrt (b);\n"
    "    return b + (2.0 * s - 1.0) * (d - b);\n"
    "  }\n"
    "  if (mode < 7.5) return s <= 0.5 ? 2.0 * b * s\n"              /* hardlight */
    "                         : 1.0 - 2.0 * (1.0 - b) * (1.0 - s);\n"
    "  if (mode < 8.5) return abs (b - s);\n"                        /* difference */
    "  if (mode < 9.5) return max (b, s);\n"                         /* lighten */
    "  return min (b, s);\n"                                         /* darken */
    "}\n"
    "vec3 gg_layer (vec3 b, vec3 s)\n"
    "{\n"
    "  vec3 f;\n"
    "  if (mode > 10.5 && mode < 11.5) f = gg_setlum (s, gg_lum (b));\n"  /* color */
    "  else if (mode > 11.5) f = gg_setlum (b, gg_lum (s));\n"           /* luminosity */
    "  else f = vec3 (gg_blend1 (b.r, s.r), gg_blend1 (b.g, s.g),\n"
    "                 gg_blend1 (b.b, s.b));\n"
    "  return b + (f - b) * opacity;\n"
    "}\n"
    "void main (void)\n"
    "{\n"
    "  vec4 c0 = TEX2D (tex, v_texcoord);\n"
    "  vec3 y = c0.rgb;\n"
    "  if (op < 0.5) {\n"
    "    y = gg_corrector (c0.rgb);\n"
    "  } else if (op < 1.5) {\n"
    "#ifdef HAVE_LUT\n"
    "    if (lutok > 0.5) {\n"
    "      vec3 n = clamp ((c0.rgb - domain_min) / (domain_max - domain_min),\n"
    "                      0.0, 1.0);\n"
    "      vec3 c = (n * (lut_size - 1.0) + 0.5) / lut_size;\n"
    "      vec3 graded = TEX3D (lut, c).rgb;\n"
    "      y = mix (c0.rgb, graded, intensity);\n"
    "    }\n"
    "#endif\n"
    "  } else if (op < 2.5) {\n"
    "    y = c0.rgb * w[0];\n"
    "    if (nin > 1.5) y = y + TEX2D (in1, v_texcoord).rgb * w[1];\n"
    "    if (nin > 2.5) y = y + TEX2D (in2, v_texcoord).rgb * w[2];\n"
    "    if (nin > 3.5) y = y + TEX2D (in3, v_texcoord).rgb * w[3];\n"
    "    if (nin > 4.5) y = y + TEX2D (in4, v_texcoord).rgb * w[4];\n"
    "    if (nin > 5.5) y = y + TEX2D (in5, v_texcoord).rgb * w[5];\n"
    "  } else if (op < 3.5) {\n"
    "    if (nin > 1.5) y = gg_layer (y, TEX2D (in1, v_texcoord).rgb);\n"
    "    if (nin > 2.5) y = gg_layer (y, TEX2D (in2, v_texcoord).rgb);\n"
    "    if (nin > 3.5) y = gg_layer (y, TEX2D (in3, v_texcoord).rgb);\n"
    "    if (nin > 4.5) y = gg_layer (y, TEX2D (in4, v_texcoord).rgb);\n"
    "    if (nin > 5.5) y = gg_layer (y, TEX2D (in5, v_texcoord).rgb);\n"
    "  }\n"
    "  fragColor = vec4 (y, c0.a);\n"
    "}\n";

static const gchar *graph_vert_modern =
    "in vec4 a_position;\n"
    "in vec2 a_texcoord;\n"
    "out vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";
static const gchar *graph_vert_legacy =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texcoord;\n"
    "varying vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";
static const gchar *graph_frag_prologue_modern =
    "in vec2 v_texcoord;\n"
    "out vec4 fragColor;\n"
    "#define TEX2D texture\n"
    "#define TEX3D texture\n"
    "#define SAMPLER3D sampler3D\n";
static const gchar *graph_frag_prologue_legacy =
    "varying vec2 v_texcoord;\n"
    "#define fragColor gl_FragColor\n"
    "#define TEX2D texture2D\n"
    "#define TEX3D texture3D\n"
    "#define SAMPLER3D sampler3D\n";

/* Same three dialects as gstglwipe.c's gst_gl_wipe_build_shader(). The LUT
 * code is compiled in only where 3D textures exist (desktop GL). */
static GstGLShader *
gst_gl_grade_graph_build_shader (GstGLContext * context, gboolean * have_lut,
    GError ** error)
{
  GstGLSLVersion version;
  GstGLSLProfile profile;
  const gchar *vert_src, *frag_prologue, *version_line;
  const gchar *frag_precision = "";
  const gchar *lut_define = "#define HAVE_LUT 1\n";
  gchar *frag, *vert;
  GstGLSLStage *vert_stage, *frag_stage;

  if (gst_gl_context_supports_glsl_profile_version (context,
          GST_GLSL_VERSION_150, GST_GLSL_PROFILE_CORE)) {
    version = GST_GLSL_VERSION_150;
    profile = GST_GLSL_PROFILE_CORE;
    version_line = "#version 150\n";
    vert_src = graph_vert_modern;
    frag_prologue = graph_frag_prologue_modern;
  } else if (gst_gl_context_check_gl_version (context, GST_GL_API_GLES2, 2, 0)
      && !gst_gl_context_check_gl_version (context, GST_GL_API_OPENGL, 2, 0)) {
    version = GST_GLSL_VERSION_100;
    profile = GST_GLSL_PROFILE_ES;
    version_line = "#version 100\n";
    frag_precision = "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
        "precision highp float;\n"
        "#else\n" "precision mediump float;\n" "#endif\n";
    vert_src = graph_vert_legacy;
    frag_prologue = graph_frag_prologue_legacy;
    lut_define = "";
  } else {
    version = GST_GLSL_VERSION_120;
    profile = GST_GLSL_PROFILE_COMPATIBILITY;
    version_line = "#version 120\n";
    vert_src = graph_vert_legacy;
    frag_prologue = graph_frag_prologue_legacy;
  }
  if (!context->gl_vtable->TexImage3D)
    lut_define = "";
  *have_lut = lut_define[0] != '\0';

  vert = g_strconcat (version_line, vert_src, NULL);
  frag = g_strconcat (version_line, frag_precision, lut_define, frag_prologue,
      graph_frag_body, NULL);

  vert_stage = gst_glsl_stage_new_with_string (context, GL_VERTEX_SHADER,
      version, profile, vert);
  frag_stage = gst_glsl_stage_new_with_string (context, GL_FRAGMENT_SHADER,
      version, profile, frag);
  g_free (vert);
  g_free (frag);

  return gst_gl_shader_new_link_with_stages (context, error,
      vert_stage, frag_stage, NULL);
}

/* ---------------------------------------------------------------- GL side */

static void
gst_gl_grade_graph_free_luts (GstGLGradeGraph * self, const GstGLFuncs * gl,
    GgGraph * keep)
{
  for (guint i = 0; i < self->luts->len;) {
    GlLut *e = &g_array_index (self->luts, GlLut, i);
    gboolean used = FALSE;
    for (gint n = 0; keep && n < keep->n_nodes && !used; n++)
      used = keep->nodes[n].lut == e->lut;
    if (used) {
      i++;
      continue;
    }
    if (e->tex && gl)
      gl->DeleteTextures (1, &e->tex);
    gcc_lut3d_unref (e->lut);
    g_array_remove_index_fast (self->luts, i);
  }
}

static guint
gst_gl_grade_graph_lut_tex (GstGLGradeGraph * self, const GccLut3D * l)
{
  for (guint i = 0; i < self->luts->len; i++) {
    GlLut *e = &g_array_index (self->luts, GlLut, i);
    if (e->lut == l)
      return e->tex;
  }
  return 0;
}

/* Uploads what `g` needs (curve rows, LUT textures) and drops the rest. */
static void
gst_gl_grade_graph_upload (GstGLGradeGraph * self, GstGLContext * context,
    GgGraph * g)
{
  const GstGLFuncs *gl = context->gl_vtable;

  if (g->n_curve_rows > 0) {
    gsize row = CURVE_TABLE_SIZE * 4;
    guint8 *data = g_malloc0 (row * g->n_curve_rows);
    for (gint i = 0; i < g->n_nodes; i++)
      if (g->nodes[i].curve_row >= 0)
        memcpy (data + row * g->nodes[i].curve_row, g->nodes[i].curve_table,
            row);
    if (!self->curve_tex)
      gl->GenTextures (1, &self->curve_tex);
    gl->ActiveTexture (GL_TEXTURE0);
    gl->BindTexture (GL_TEXTURE_2D, self->curve_tex);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl->PixelStorei (GL_UNPACK_ALIGNMENT, 4);
    gl->TexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, CURVE_TABLE_SIZE,
        g->n_curve_rows, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    g_free (data);
  }

  gst_gl_grade_graph_free_luts (self, gl, g);
  for (gint n = 0; n < g->n_nodes; n++) {
    GccLut3D *l = g->nodes[n].lut;
    GlLut e;
    gboolean used = FALSE;
    if (!l || gst_gl_grade_graph_lut_tex (self, l))
      continue;
    for (gint o = 0; o < g->n_ops && !used; o++)
      used = g->ops[o].node == n;
    if (!used)
      continue;
    if (!self->have_lut_shader) {
      if (!self->lut_unsupported_logged) {
        self->lut_unsupported_logged = TRUE;
        g_warning ("gccgradegraph: no 3D textures in this GL context (GLES); "
            "LUT nodes of the grade pass the picture through");
      }
      continue;
    }
    e.lut = gcc_lut3d_ref (l);
    e.tex = 0;
    gl->GenTextures (1, &e.tex);
    gl->ActiveTexture (GL_TEXTURE2);
    gl->BindTexture (GL_TEXTURE_3D, e.tex);
    gl->TexParameteri (GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl->TexParameteri (GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->TexParameteri (GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl->TexParameteri (GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl->TexParameteri (GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    gl->PixelStorei (GL_UNPACK_ALIGNMENT, 4);
    gl->TexImage3D (GL_TEXTURE_3D, 0, GL_RGB16F, l->size, l->size, l->size, 0,
        GL_RGB, GL_FLOAT, l->data);
    gl->BindTexture (GL_TEXTURE_3D, 0);
    g_array_append_val (self->luts, e);
  }

  if (self->gl_graph)
    gg_graph_unref (self->gl_graph);
  self->gl_graph = gg_graph_ref (g);
}

static gboolean
gst_gl_grade_graph_ensure_pool (GstGLGradeGraph * self, GstGLContext * context)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  const gint w = GST_VIDEO_INFO_WIDTH (&filter->out_info);
  const gint h = GST_VIDEO_INFO_HEIGHT (&filter->out_info);
  GstStructure *config;

  if (self->pool && self->pool_w == w && self->pool_h == h)
    return TRUE;
  if (self->pool) {
    gst_buffer_pool_set_active (self->pool, FALSE);
    gst_object_unref (self->pool);
    self->pool = NULL;
  }
  if (!filter->out_caps)
    return FALSE;
  {
    /* 16-bit intermediates where the context can render to RGBA16 */
    const gboolean deep = gst_gl_format_is_supported (context, GST_GL_RGBA16);
    GstVideoInfo vi;
    GstCaps *caps = gst_caps_copy (filter->out_caps);
    gst_caps_set_simple (caps, "format", G_TYPE_STRING,
        deep ? "RGBA64_LE" : "RGBA", NULL);
    if (!deep && !self->shallow_logged) {
      self->shallow_logged = TRUE;
      g_warning ("gccgradegraph: this GL context cannot render to RGBA16; "
          "the grade's intermediate results are 8-bit");
    }
    if (!gst_video_info_from_caps (&vi, caps)) {
      gst_caps_unref (caps);
      return FALSE;
    }
    self->pool = gst_gl_buffer_pool_new (context);
    config = gst_buffer_pool_get_config (self->pool);
    gst_buffer_pool_config_set_params (config, caps,
        GST_VIDEO_INFO_SIZE (&vi), 0, 0);
    gst_caps_unref (caps);
  }
  if (!gst_buffer_pool_set_config (self->pool, config)
      || !gst_buffer_pool_set_active (self->pool, TRUE)) {
    gst_object_unref (self->pool);
    self->pool = NULL;
    return FALSE;
  }
  self->pool_w = w;
  self->pool_h = h;
  return TRUE;
}

static void
gst_gl_grade_graph_set_op_uniforms (GstGLGradeGraph * self,
    const GstGLFuncs * gl, GgGraph * g, const GgOp * op, gfloat opv)
{
  GstGLShader *sh = self->shader;
  gfloat w[GG_MAX_IN] = { 0 };

  gst_gl_shader_set_uniform_1i (sh, "curves", 0);
  gst_gl_shader_set_uniform_1i (sh, "in1", 3);
  gst_gl_shader_set_uniform_1i (sh, "in2", 4);
  gst_gl_shader_set_uniform_1i (sh, "in3", 5);
  gst_gl_shader_set_uniform_1i (sh, "in4", 6);
  gst_gl_shader_set_uniform_1i (sh, "in5", 7);
  if (self->have_lut_shader)
    gst_gl_shader_set_uniform_1i (sh, "lut", 2);
  gst_gl_shader_set_uniform_1f (sh, "op", opv);
  gst_gl_shader_set_uniform_1f (sh, "nin", op ? (gfloat) op->n_in : 1.0f);
  if (!op)
    return;

  const GgNode *n = &g->nodes[op->node];
  switch (op->kind) {
    case GG_OP_CORRECTOR:{
      const GccGradeConsts *k = &n->k;
      gl->ActiveTexture (GL_TEXTURE0);
      gl->BindTexture (GL_TEXTURE_2D, self->curve_tex);
      gst_gl_shader_set_uniform_1f (sh, "usecurves",
          n->use_curves && n->curve_row >= 0 ? 1.0f : 0.0f);
      gst_gl_shader_set_uniform_1f (sh, "curvev", n->curve_row >= 0 ?
          ((gfloat) n->curve_row + 0.5f) / (gfloat) MAX (g->n_curve_rows, 1) :
          0.5f);
      gst_gl_shader_set_uniform_3fv (sh, "wb", 1, k->wb);
      gst_gl_shader_set_uniform_3fv (sh, "lift", 1, k->lift);
      gst_gl_shader_set_uniform_3fv (sh, "gain", 1, k->gain);
      gst_gl_shader_set_uniform_3fv (sh, "power", 1, k->power);
      gst_gl_shader_set_uniform_3fv (sh, "usepow", 1, k->use_pow);
      gst_gl_shader_set_uniform_3fv (sh, "offs", 1, k->offset);
      gst_gl_shader_set_uniform_1f (sh, "contrast", k->contrast);
      gst_gl_shader_set_uniform_1f (sh, "pivot", k->pivot);
      gst_gl_shader_set_uniform_1f (sh, "saturation", k->saturation);
      gcc_grade_set_uniforms (sh, k);
      break;
    }
    case GG_OP_LUT3D:{
      guint tex = n->lut ? gst_gl_grade_graph_lut_tex (self, n->lut) : 0;
      gst_gl_shader_set_uniform_1f (sh, "lutok", tex ? 1.0f : 0.0f);
      if (tex) {
        gl->ActiveTexture (GL_TEXTURE2);
        gl->BindTexture (GL_TEXTURE_3D, tex);
        gst_gl_shader_set_uniform_1f (sh, "lut_size", (gfloat) n->lut->size);
        gst_gl_shader_set_uniform_1f (sh, "intensity", n->intensity);
        gst_gl_shader_set_uniform_3fv (sh, "domain_min", 1, n->lut->dmin);
        gst_gl_shader_set_uniform_3fv (sh, "domain_max", 1, n->lut->dmax);
      }
      break;
    }
    case GG_OP_SUM:
    case GG_OP_LAYER:
      for (gint i = 0; i < op->n_in; i++)
        w[i] = op->w[i];
      gst_gl_shader_set_uniform_1fv (sh, "w", GG_MAX_IN, w);
      gst_gl_shader_set_uniform_1f (sh, "mode", (gfloat) n->mode);
      gst_gl_shader_set_uniform_1f (sh, "opacity", n->opacity);
      break;
  }
}

/* ------------------------------------------------------- node thumbnails */

typedef struct
{
  GstGLGradeGraph *self;
  GstGLMemory *src;
  gint x, y, w, h;
} ThumbDraw;

/* Draws one source texture downscaled into its atlas cell (copy op; the
 * draw is a single bilinear tap per thumbnail pixel). */
static gboolean
gst_gl_grade_graph_draw_cell (gpointer data)
{
  ThumbDraw *d = data;
  GstGLFilter *filter = GST_GL_FILTER (d->self);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  const GstGLFuncs *gl = context->gl_vtable;

  gl->Viewport (d->x, d->y, d->w, d->h);
  gst_gl_shader_use (d->self->shader);
  gl->ActiveTexture (GL_TEXTURE1);
  gl->BindTexture (GL_TEXTURE_2D, gst_gl_memory_get_texture_id (d->src));
  gst_gl_shader_set_uniform_1i (d->self->shader, "tex", 1);
  gst_gl_filter_draw_fullscreen_quad (filter);
  return TRUE;
}

typedef struct
{
  gboolean on;
  gint n, cols, cw, ch;
  gint *slots;
  gchar *ids;
  GstBuffer *atlas;
  GstGLMemory *mem;
} Thumbs;

static gboolean
gst_gl_grade_graph_thumbs_begin (GstGLGradeGraph * self, GstGLContext * context,
    GgGraph * g, Thumbs * t)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  gint rows, aw, ah;
  gboolean on;
  gint width;
  guint gen;

  memset (t, 0, sizeof (*t));
  g_mutex_lock (&self->lock);
  on = self->node_thumbs;
  width = self->node_thumb_width;
  gen = self->graph_gen;
  g_mutex_unlock (&self->lock);
  if (!on)
    return FALSE;
  if (!gg_thumbs_due (&self->thumb_clock, GST_BUFFER_PTS (filter->inbuf), gen,
          width))
    return FALSE;

  t->n = gg_thumb_entries (g, &t->slots, &t->ids);
  gg_thumb_geometry (GST_VIDEO_INFO_WIDTH (&filter->out_info),
      GST_VIDEO_INFO_HEIGHT (&filter->out_info), width, t->n, &t->cw, &t->ch,
      &t->cols, &rows);
  aw = t->cw * t->cols;
  ah = t->ch * rows;
  if (!self->atlas_pool || self->atlas_w != aw || self->atlas_h != ah) {
    GstCaps *caps = gst_caps_copy (filter->out_caps);
    GstVideoInfo vi;
    GstStructure *config;
    if (self->atlas_pool) {
      gst_buffer_pool_set_active (self->atlas_pool, FALSE);
      gst_object_unref (self->atlas_pool);
      self->atlas_pool = NULL;
    }
    gst_caps_set_simple (caps, "format", G_TYPE_STRING, "RGBA", "width",
        G_TYPE_INT, aw, "height", G_TYPE_INT, ah, NULL);
    gst_video_info_from_caps (&vi, caps);
    self->atlas_pool = gst_gl_buffer_pool_new (context);
    config = gst_buffer_pool_get_config (self->atlas_pool);
    gst_buffer_pool_config_set_params (config, caps, GST_VIDEO_INFO_SIZE (&vi),
        0, 0);
    gst_caps_unref (caps);
    if (!gst_buffer_pool_set_config (self->atlas_pool, config)
        || !gst_buffer_pool_set_active (self->atlas_pool, TRUE)) {
      gst_object_unref (self->atlas_pool);
      self->atlas_pool = NULL;
    }
    self->atlas_w = aw;
    self->atlas_h = ah;
  }
  if (!self->atlas_pool
      || gst_buffer_pool_acquire_buffer (self->atlas_pool, &t->atlas,
          NULL) != GST_FLOW_OK) {
    g_free (t->slots);
    g_free (t->ids);
    return FALSE;
  }
  t->mem = (GstGLMemory *) gst_buffer_peek_memory (t->atlas, 0);
  t->on = TRUE;
  return TRUE;
}

/* Draws every atlas entry whose slot is `slot` from texture `src`. */
static void
gst_gl_grade_graph_thumbs_slot (GstGLGradeGraph * self, Thumbs * t, gint slot,
    GstGLMemory * src)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  GstMapInfo map;

  if (!t->on || !src)
    return;
  for (gint i = 0; i < t->n; i++) {
    ThumbDraw d;
    if (t->slots[i] != slot)
      continue;
    if (filter->default_shader != self->shader) {
      filter->default_shader = self->shader;
      filter->valid_attributes = FALSE;
    }
    gst_gl_shader_use (self->shader);
    gst_gl_grade_graph_set_op_uniforms (self, NULL, NULL, NULL, OPV_COPY);
    d.self = self;
    d.src = src;
    d.x = (i % t->cols) * t->cw;
    d.y = (i / t->cols) * t->ch;
    d.w = t->cw;
    d.h = t->ch;
    if (!gst_memory_map ((GstMemory *) t->mem, &map,
            GST_MAP_WRITE | GST_MAP_GL))
      continue;
    gst_gl_framebuffer_draw_to_texture (filter->fbo, t->mem,
        gst_gl_grade_graph_draw_cell, &d);
    gst_memory_unmap ((GstMemory *) t->mem, &map);
  }
}

/* Reads the atlas back (tiny) and posts it. */
static void
gst_gl_grade_graph_thumbs_end (GstGLGradeGraph * self, Thumbs * t)
{
  GstVideoFrame vf;
  GstVideoInfo vi;

  if (!t->on)
    return;
  gst_video_info_set_format (&vi, GST_VIDEO_FORMAT_RGBA, self->atlas_w,
      self->atlas_h);
  if (gst_video_frame_map (&vf, &vi, t->atlas, GST_MAP_READ)) {
    const gsize row = (gsize) self->atlas_w * 4;
    GstBuffer *out = gst_buffer_new_allocate (NULL, row * self->atlas_h, NULL);
    GstMapInfo om;
    gst_buffer_map (out, &om, GST_MAP_WRITE);
    for (gint y = 0; y < self->atlas_h; y++)
      memcpy (om.data + row * y, (guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&vf, 0)
          + (gsize) GST_VIDEO_FRAME_PLANE_STRIDE (&vf, 0) * y, row);
    gst_buffer_unmap (out, &om);
    gst_video_frame_unmap (&vf);
    gg_thumb_post (GST_ELEMENT (self), t->ids, t->n, t->cols, t->cw, t->ch,
        GST_BUFFER_PTS (GST_GL_FILTER (self)->inbuf), out);
  }
  gst_buffer_unref (t->atlas);
  g_free (t->slots);
  g_free (t->ids);
  t->on = FALSE;
}

static gboolean
gst_gl_grade_graph_filter_texture (GstGLFilter * filter, GstGLMemory * in,
    GstGLMemory * out)
{
  GstGLGradeGraph *self = GST_GL_GRADE_GRAPH (filter);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  const GstGLFuncs *gl = context->gl_vtable;
  GgGraph *g;
  GstBuffer **bufs;
  GstGLMemory **mem;
  gboolean ok = TRUE, wrote_out = FALSE;
  Thumbs thumbs;

  if (!self->shader) {
    GError *err = NULL;
    self->shader = gst_gl_grade_graph_build_shader (context,
        &self->have_lut_shader, &err);
    if (!self->shader) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("failed to compile grade graph shader: %s",
              err ? err->message : "unknown"));
      g_clear_error (&err);
      return FALSE;
    }
  }

  g_mutex_lock (&self->lock);
  g = gg_graph_ref (self->graph);
  g_mutex_unlock (&self->lock);

  if (g != self->gl_graph)
    gst_gl_grade_graph_upload (self, context, g);

  if (g->n_ops > 0 && !gst_gl_grade_graph_ensure_pool (self, context)) {
    GST_ELEMENT_ERROR (self, RESOURCE, FAILED, (NULL),
        ("could not create the intermediate texture pool"));
    gg_graph_unref (g);
    return FALSE;
  }

  bufs = g_new0 (GstBuffer *, g->n_slots);
  mem = g_new0 (GstGLMemory *, g->n_slots);
  mem[0] = in;

  /* node thumbnails: each slot is drawn into the atlas while it exists */
  gst_gl_grade_graph_thumbs_begin (self, context, g, &thumbs);
  gst_gl_grade_graph_thumbs_slot (self, &thumbs, 0, in);

  gst_gl_shader_use (self->shader);
  for (gint i = 0; i < g->n_ops && ok; i++) {
    const GgOp *op = &g->ops[i];
    GstGLMemory *target;
    GstMapInfo map;
    gfloat opv;

    if (i == g->n_ops - 1 && op->out == g->final_slot) {
      target = out;
      wrote_out = TRUE;
    } else {
      GstBuffer *b = NULL;
      if (gst_buffer_pool_acquire_buffer (self->pool, &b, NULL) != GST_FLOW_OK
          || !b) {
        ok = FALSE;
        break;
      }
      bufs[op->out] = b;
      target = mem[op->out] = (GstGLMemory *) gst_buffer_peek_memory (b, 0);
    }

    switch (op->kind) {
      case GG_OP_CORRECTOR: opv = OPV_CORRECTOR; break;
      case GG_OP_LUT3D: opv = OPV_LUT; break;
      case GG_OP_SUM: opv = OPV_SUM; break;
      default: opv = OPV_LAYER; break;
    }
    gst_gl_shader_use (self->shader);
    gst_gl_grade_graph_set_op_uniforms (self, gl, g, op, opv);
    for (gint k = 1; k < op->n_in; k++) {
      gl->ActiveTexture (GL_TEXTURE3 + (k - 1));
      gl->BindTexture (GL_TEXTURE_2D, gst_gl_memory_get_texture_id (mem[op->in[k]]));
    }

    if (target != out && !gst_memory_map ((GstMemory *) target, &map,
            GST_MAP_WRITE | GST_MAP_GL)) {
      ok = FALSE;
      break;
    }
    gst_gl_filter_render_to_target_with_shader (filter, mem[op->in[0]], target,
        self->shader);
    if (target != out)
      gst_memory_unmap ((GstMemory *) target, &map);
    gst_gl_grade_graph_thumbs_slot (self, &thumbs, op->out, target);

    /* release the intermediates this op read for the last time */
    for (gint k = 0; k < op->n_in; k++) {
      gint s = op->in[k];
      if (s != 0 && g->last_use[s] == i && bufs[s]) {
        gst_buffer_unref (bufs[s]);
        bufs[s] = NULL;
        mem[s] = NULL;
      }
    }
  }

  if (ok && !wrote_out) {
    /* passthrough graph (or a result that is not the last op's): copy */
    gst_gl_shader_use (self->shader);
    gst_gl_grade_graph_set_op_uniforms (self, gl, g, NULL, OPV_COPY);
    gst_gl_filter_render_to_target_with_shader (filter, mem[g->final_slot],
        out, self->shader);
  }

  gst_gl_grade_graph_thumbs_end (self, &thumbs);
  for (gint s = 0; s < g->n_slots; s++)
    if (bufs[s])
      gst_buffer_unref (bufs[s]);
  g_free (bufs);
  g_free (mem);
  gg_graph_unref (g);
  if (!ok)
    GST_ELEMENT_ERROR (self, RESOURCE, FAILED, (NULL),
        ("could not get an intermediate texture"));
  return ok;
}

static void
gst_gl_grade_graph_gl_stop (GstGLBaseFilter * base)
{
  GstGLGradeGraph *self = GST_GL_GRADE_GRAPH (base);
  const GstGLFuncs *gl = base->context ? base->context->gl_vtable : NULL;

  if (self->pool) {
    gst_buffer_pool_set_active (self->pool, FALSE);
    gst_object_unref (self->pool);
    self->pool = NULL;
  }
  if (self->atlas_pool) {
    gst_buffer_pool_set_active (self->atlas_pool, FALSE);
    gst_object_unref (self->atlas_pool);
    self->atlas_pool = NULL;
  }
  memset (&self->thumb_clock, 0, sizeof (self->thumb_clock));
  if (self->curve_tex && gl) {
    gl->DeleteTextures (1, &self->curve_tex);
  }
  self->curve_tex = 0;
  gst_gl_grade_graph_free_luts (self, gl, NULL);
  if (self->gl_graph) {
    gg_graph_unref (self->gl_graph);
    self->gl_graph = NULL;      /* re-upload on a new context */
  }
  if (self->shader) {
    gst_object_unref (self->shader);
    self->shader = NULL;
  }

  GST_GL_BASE_FILTER_CLASS (gst_gl_grade_graph_parent_class)->gl_stop (base);
}

/* ---------------------------------------------------------------- GObject */

static void
gst_gl_grade_graph_set_graph (GstGLGradeGraph * self, const gchar * s)
{
  GgGraph *g, *old;
  gchar *warn = NULL;

  g_mutex_lock (&self->lock);
  if (g_strcmp0 (s, self->graph_str) == 0) {
    g_mutex_unlock (&self->lock);
    return;
  }
  g_mutex_unlock (&self->lock);

  g = gg_graph_new (s);         /* parse (and LUT loading) outside the lock */
  if (!g->valid)
    warn = g_strdup_printf ("invalid grade graph (%s): the grade passes the "
        "picture through", g->error);
  else if (g->warnings->len)
    warn = g_strdup ((const gchar *) g_ptr_array_index (g->warnings, 0));

  g_mutex_lock (&self->lock);
  g_free (self->graph_str);
  self->graph_str = g_strdup (s);
  old = self->graph;
  self->graph = g;
  self->graph_gen++;
  if (warn && g_strcmp0 (warn, self->last_warning) != 0) {
    g_warning ("gccgradegraph %s: %s", GST_OBJECT_NAME (self), warn);
    g_free (self->last_warning);
    self->last_warning = warn;
    warn = NULL;
  } else if (!warn) {
    g_free (self->last_warning);
    self->last_warning = NULL;
  }
  g_mutex_unlock (&self->lock);
  g_free (warn);
  gg_graph_unref (old);
}

static void
gst_gl_grade_graph_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstGLGradeGraph *self = GST_GL_GRADE_GRAPH (object);

  switch (prop_id) {
    case PROP_GRAPH:
      gst_gl_grade_graph_set_graph (self, g_value_get_string (value));
      break;
    case PROP_NODE_THUMBS:
      g_mutex_lock (&self->lock);
      self->node_thumbs = g_value_get_boolean (value);
      self->graph_gen++;        /* first frame after switching on: now */
      g_mutex_unlock (&self->lock);
      break;
    case PROP_NODE_THUMB_WIDTH:
      g_mutex_lock (&self->lock);
      self->node_thumb_width = g_value_get_int (value);
      g_mutex_unlock (&self->lock);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
}

static void
gst_gl_grade_graph_get_property (GObject * object, guint prop_id,
    GValue * value, GParamSpec * pspec)
{
  GstGLGradeGraph *self = GST_GL_GRADE_GRAPH (object);

  switch (prop_id) {
    case PROP_GRAPH:
      g_mutex_lock (&self->lock);
      g_value_set_string (value, self->graph_str);
      g_mutex_unlock (&self->lock);
      break;
    case PROP_NODE_THUMBS:
      g_value_set_boolean (value, self->node_thumbs);
      break;
    case PROP_NODE_THUMB_WIDTH:
      g_value_set_int (value, self->node_thumb_width);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
}

static void
gst_gl_grade_graph_finalize (GObject * object)
{
  GstGLGradeGraph *self = GST_GL_GRADE_GRAPH (object);

  /* GL objects are gone with gl_stop; only the references stay here */
  for (guint i = 0; i < self->luts->len; i++)
    gcc_lut3d_unref (g_array_index (self->luts, GlLut, i).lut);
  g_array_unref (self->luts);
  gg_graph_unref (self->gl_graph);
  gg_graph_unref (self->graph);
  g_free (self->graph_str);
  g_free (self->last_warning);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_gl_grade_graph_parent_class)->finalize (object);
}

static void
gst_gl_grade_graph_class_init (GstGLGradeGraphClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  gobject_class->set_property = gst_gl_grade_graph_set_property;
  gobject_class->get_property = gst_gl_grade_graph_get_property;
  gobject_class->finalize = gst_gl_grade_graph_finalize;

  g_object_class_install_property (gobject_class, PROP_GRAPH,
      g_param_spec_string ("graph", "Graph",
          "The grade's node graph as JSON: {\"nodes\":[...],\"links\":[...]} "
          "(see gstgradegraphcommon.h). Empty = passthrough.", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_NODE_THUMBS,
      g_param_spec_boolean ("node-thumbs", "Node thumbnails",
          "Post a \"gcs-node-thumbs\" element message with a small picture "
          "of the source and of every node's output (rate-limited, see "
          "gstgradegraphcommon.h)", FALSE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_NODE_THUMB_WIDTH,
      g_param_spec_int ("node-thumb-width", "Node thumbnail width",
          "Width of one node thumbnail (height by the frame's aspect)", 8,
          GG_THUMB_MAX_WIDTH, 128, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  gst_element_class_set_static_metadata (element_class,
      "Colour grade node graph (GPU)", "Filter/Effect/Video",
      "A colour grade: corrector and 3D LUT nodes connected by serial, "
      "parallel and layer mixer links, on the GPU", "GPU Cine Studio");

  GST_GL_BASE_FILTER_CLASS (klass)->gl_stop = gst_gl_grade_graph_gl_stop;
  GST_GL_FILTER_CLASS (klass)->filter_texture =
      gst_gl_grade_graph_filter_texture;

  gst_gl_filter_add_rgba_pad_templates (GST_GL_FILTER_CLASS (klass));
}

static void
gst_gl_grade_graph_init (GstGLGradeGraph * self)
{
  g_mutex_init (&self->lock);
  self->graph = gg_graph_new (NULL);
  self->luts = g_array_new (FALSE, TRUE, sizeof (GlLut));
  self->node_thumb_width = 128;
}

gboolean
gst_gl_grade_graph_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_gl_grade_graph_debug, "gccgradegraph", 0,
      "GPU colour grade node graph");
  return gst_element_register (NULL, "gccgradegraph", GST_RANK_NONE,
      GST_TYPE_GL_GRADE_GRAPH);
}
