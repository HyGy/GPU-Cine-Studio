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
#include "../cpu/gstcut.h"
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
  PROP_PROBE_NODE,
  PROP_PROBE_WIDTH,
  PROP_BYPASS_EMPTY,
  PROP_TIME_OFFSET,
};

typedef struct
{
  GccLut3D *lut;                /* owned ref */
  guint tex;
} GlLut;

typedef struct
{
  GccPicture *pic;              /* owned ref */
  gint level;
  guint tex;
} GlPic;

typedef struct
{
  GccObjField *field;           /* owned ref: what is in the texture */
  guint tex;
  gboolean used;                /* by this frame */
} GlObj;

typedef struct
{
  GstBufferPool *pool;
  gint w, h;
  guint used;                   /* the frame that used it last */
} FxPool;
#define FX_POOLS 16

struct _GstGLGradeGraph
{
  GstGLFilter parent;

  /* written on the app/streaming thread, read on the GL thread */
  GMutex lock;
  gboolean bypass_empty;        /* no nodes: hand the buffers through */
  gint64 time_offset;           /* ns: media time of stream time 0 */
  gchar *graph_str;
  GgGraph *graph;
  gchar *last_warning;
  guint graph_gen;              /* ++ per new graph (thumbnail refresh) */
  gboolean node_thumbs;
  gint node_thumb_width;
  gchar *probe_node;            /* "" = no probe */
  gint probe_width;
  guint probe_gen;              /* ++ per probe change */

  /* GL-thread-only */
  GstGLShader *shader;
  GstGLShader *key_shader;      /* GG_OP_KEY's passes, made when needed */
  gboolean have_lut_shader;
  gboolean have_matte_shader;   /* window texture (GL 3 / GLES 3) */
  guint matte_tex;
  gint matte_rows;
  gboolean matte_unsupported_logged;
  GgGraph *gl_graph;            /* plan whose textures are uploaded (ref) */
  guint curve_tex;
  GArray *luts;                 /* GlLut */
  GArray *pics;                 /* GlPic, of the Media nodes */
  GArray *objs;                 /* GlObj */
  GgObjCache obj_cache;
  gint first;                   /* the next picture follows a seek (atomic) */
  gboolean is_first;            /* this one did (rendering thread) */
  gboolean lut_unsupported_logged;
  gboolean shallow_logged;
  GstBufferPool *pool;
  gint pool_w, pool_h;
  GstBufferPool *md_pool;       /* Mid/Detail's grid-sized textures */
  gint md_w, md_h;
  GstGLShader *fx_shader;       /* GG_OP_FX's passes, made when needed */
  FxPool fx_pools[FX_POOLS];    /* its smaller pictures, one per size */
  guint fx_frame;
  guint noise_tex;
  gdouble time;                 /* media time of this picture */
  GgThumbClock thumb_clock;
  GstBufferPool *atlas_pool;
  gint atlas_w, atlas_h;
  GstBuffer *cut;               /* of the frame being made, for transform () */
  GstBufferPool *cut_pool;      /* RGBA, the frame's size (cpu/gstcut.h) */
  gint cut_w, cut_h;
  GgThumbClock probe_clock;
  /* for the atlases: the filter's own fbo has a frame-sized depth buffer,
   * which cuts off everything drawn outside the frame's size */
  GstGLFramebuffer *atlas_fbo;
  GstBufferPool *probe_pool;
  gint probe_w, probe_h;
};

G_DEFINE_TYPE (GstGLGradeGraph, gst_gl_grade_graph, GST_TYPE_GL_FILTER)

#ifndef GL_RGBA32F
#define GCS_GL_RGBA32F 0x8814
#else
#define GCS_GL_RGBA32F GL_RGBA32F
#endif
#ifndef GL_TEXTURE9
#define GL_TEXTURE9 0x84C9
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_TEXTURE8
#define GL_TEXTURE8 0x84C8
#endif

/* op uniform values */
#define OPV_CORRECTOR 0.0f
#define OPV_LUT 1.0f
#define OPV_SUM 2.0f
#define OPV_LAYER 3.0f
#define OPV_COPY 4.0f
#define OPV_MD_DOWN 5.0f
#define OPV_MD_BLUR 6.0f
#define OPV_COMPOSITE 7.0f
#define OPV_KEYMIX 8.0f
#define OPV_CHANNELS 9.0f

static const gchar *graph_matte_glsl =
    /* corrector matte (qualifier / windows): the C twin is gg_matte_at ()
     * in gstgradegraphcommon.h - same float operations, same order */
    "uniform float m_on;\n"
    "uniform float m_qual;\n"
    "uniform float m_inv;\n"
    "uniform vec4 m_r0;\n"
    "uniform vec4 m_r1;\n"
    "uniform vec4 m_r2;\n"
    "uniform vec3 m_rowon;\n"
    "uniform vec2 m_clip;\n"
    "uniform float m_nwin;\n"
    "uniform float m_row0;\n"
    "uniform float m_texh;\n"
    "uniform float m_ar;\n"
    "#ifdef HAVE_MATTE\n"
    "uniform sampler2D mwin;\n"
    "uniform sampler2D mobj;\n"
    "#endif\n"
    /* the object mask: 0 none, 1 on, 2 inverted, 3 not in this frame */
    "uniform float m_obj;\n"
    "uniform vec4 m_objr;\n"
    "uniform vec4 m_objm;\n"
    "float gg_mobj (vec2 uv)\n"
    "{\n"
    "#ifdef HAVE_MATTE\n"
    "  if (m_obj < 0.5) return 1.0;\n"
    "  if (m_obj > 2.5) return 0.0;\n"
    "  uv -= 0.5;\n"
    "  uv = vec2 (dot (m_objm.xy, uv), dot (m_objm.zw, uv)) + 0.5;\n"
    "  vec2 p = (uv - m_objr.xy) * m_objr.zw;\n"
    "  float k = TEX2D (mobj, p).r;\n"
    "  if (p.x < 0.0 || p.y < 0.0 || p.x > 1.0 || p.y > 1.0) k = 0.0;\n"
    "  return m_obj > 1.5 ? 1.0 - k : k;\n"
    "#else\n"
    "  return 1.0;\n"
    "#endif\n"
    "}\n"
    "float gg_mrange (vec4 r, float v)\n"
    "{\n"
    "  if (v >= r.x && v <= r.y) return 1.0;\n"
    "  if (v < r.x) return r.z > 0.0 ? max (0.0, 1.0 - (r.x - v) / r.z) : 0.0;\n"
    "  return r.w > 0.0 ? max (0.0, 1.0 - (v - r.y) / r.w) : 0.0;\n"
    "}\n"
    "float gg_mhue (vec4 r, float h)\n"
    "{\n"
    "  if (r.y >= 100.0) return 1.0;\n"
    "  float e = h - r.x;\n"
    "  e = e > 50.0 ? e - 100.0 : (e < -50.0 ? e + 100.0 : e);\n"
    "  float d = abs (e), s = e < 0.0 ? r.z : r.w;\n"
    "  float hw = r.y * 0.5;\n"
    "  if (d <= hw) return 1.0;\n"
    "  return s > 0.0 ? max (0.0, 1.0 - (d - hw) / s) : 0.0;\n"
    "}\n"
    "#ifdef HAVE_MATTE\n"
    "vec4 gg_wt (float row, float i)\n"
    "{\n"
    "  return TEX2D (mwin, vec2 ((i + 0.5) / GG_WIN_TEXW, (row + 0.5) / m_texh));\n"
    "}\n"
    /* gcc_q3_at (); m_r0: tolerance, below, above, their first softness;
     * m_r1: the other one, mode, samples, row */
    "float gg_mq3 (vec3 c)\n"
    "{\n"
    "  float y = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;\n"
    "  float u = (c.b - y) / 1.8556, v = (c.r - y) / 1.5748;\n"
    "  float ka = 0.0, ks = 0.0, da = 1e9, ds = 1e9;\n"
    "  int n = int (m_r1.z + 0.5);\n"
    "  for (int i = 0; i < GG_Q3_MAX; i++) {\n"
    "    if (i >= n) break;\n"
    "    vec4 s = gg_wt (m_r1.w, float (i));\n"
    "    float dy = y - s.x;\n"
    "    float over = dy < 0.0 ? -dy - m_r0.y : dy - m_r0.z;\n"
    "    float ysoft = dy < 0.0 ? m_r0.w : m_r1.x;\n"
    "    float w = over <= 0.0 ? 1.0 : ysoft > 0.0 ? 1.0 - over / ysoft : 0.0;\n"
    "    if (w <= 0.0) continue;\n"
    "    float dc = 0.0;\n"
    "    if (m_r1.y < 2.5) {\n"
    "      float soft = s.w > 1.5 ? s.w - 2.0 : s.w, k;\n"
    "      float du = u - s.y, dv = v - s.z;\n"
    "      dc = sqrt (du * du + dv * dv);\n"
    "      if (m_r1.y > 0.5 && m_r1.y < 1.5) {\n"
    "        k = 1.0 - dc / (m_r0.x + soft + 1e-6);\n"
    "        k = k <= 0.0 ? 0.0 : k * k * (3.0 - 2.0 * k);\n"
    "      } else {\n"
    "        k = dc <= m_r0.x ? 1.0 : soft > 1e-6 ? 1.0 - (dc - m_r0.x) / soft : 0.0;\n"
    "      }\n"
    "      if (k <= 0.0) continue;\n"
    "      w *= k;\n"
    "    }\n"
    "    float d = sqrt (dc * dc + 0.25 * dy * dy);\n"
    "    if (s.w > 1.5) { ks = max (ks, w); ds = min (ds, d); }\n"
    "    else { ka = max (ka, w); da = min (da, d); }\n"
    "  }\n"
    "  if (ka > 0.0 && ks > 0.0)\n"
    "    ka *= 1.0 - ks * clamp ((da / (da + ds + 1e-6) - 0.25) / 0.25, 0.0, 1.0);\n"
    "  return ka;\n"
    "}\n"
    "#endif\n"
    "float gg_mqual (vec3 c)\n"
    "{\n"
    "  float w = 1.0;\n"
    "#ifdef HAVE_MATTE\n"
    "  if (m_qual > 2.5) return gg_mq3 (c);\n"
    "#endif\n"
    "  if (m_qual < 1.5) {\n"
    "    float mx = max (max (c.r, c.g), c.b);\n"
    "    float mn = min (min (c.r, c.g), c.b);\n"
    "    float ch = mx - mn;\n"
    "    float hd = 0.0;\n"
    "    if (ch > 1e-9) {\n"
    "      if (mx == c.r) hd = 60.0 * mod ((c.g - c.b) / ch + 6.0, 6.0);\n"
    "      else if (mx == c.g) hd = 60.0 * ((c.b - c.r) / ch + 2.0);\n"
    "      else hd = 60.0 * ((c.r - c.g) / ch + 4.0);\n"
    "    }\n"
    "    float h = mod (hd - 280.0 + 720.0, 360.0) / 3.6;\n"
    "    float L = (mx + mn) * 0.5;\n"
    "    float s = ch < 1e-9 ? 0.0\n"
    "        : 100.0 * min (1.0, ch / (1.0 - abs (2.0 * L - 1.0) + 1e-9));\n"
    "    float l = 100.0 * clamp (0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b,\n"
    "                             0.0, 1.0);\n"
    "    if (m_rowon.x > 0.5) w *= gg_mhue (m_r0, h);\n"
    "    if (m_rowon.y > 0.5) w *= gg_mrange (m_r1, s);\n"
    "    if (m_rowon.z > 0.5) w *= gg_mrange (m_r2, l);\n"
    "  } else {\n"
    "    if (m_rowon.x > 0.5) w *= gg_mrange (m_r0, c.r * 100.0);\n"
    "    if (m_rowon.y > 0.5) w *= gg_mrange (m_r1, c.g * 100.0);\n"
    "    if (m_rowon.z > 0.5) w *= gg_mrange (m_r2, c.b * 100.0);\n"
    "  }\n"
    "  return w;\n"
    "}\n"
    "#ifdef HAVE_MATTE\n"
    "float gg_mseg (vec2 p, vec2 a, vec2 b)\n"
    "{\n"
    "  float dx = b.x - a.x, dy = b.y - a.y, L = dx * dx + dy * dy;\n"
    "  float t = L > 0.0 ? clamp (((p.x - a.x) * dx + (p.y - a.y) * dy) / L,\n"
    "                             0.0, 1.0) : 0.0;\n"
    "  float ex = p.x - (a.x + t * dx), ey = p.y - (a.y + t * dy);\n"
    "  return sqrt (ex * ex + ey * ey);\n"
    "}\n"
    "float gg_mwin (float row, vec2 uv)\n"
    "{\n"
    "  vec4 t0 = gg_wt (row, 0.0);\n"
    "  vec4 t1 = gg_wt (row, 1.0);\n"
    "  vec4 t2 = gg_wt (row, 2.0);\n"
    "  float dx = (uv.x - t1.x) * m_ar, dy = uv.y - t1.y;\n"
    "  float lx = dx * t2.x - dy * t2.y, ly = dx * t2.y + dy * t2.x;\n"
    "  float soft = t0.w, w, d;\n"
    "  if (t0.x > 3.5) {\n"
    "    w = soft > 1e-6 ? clamp (0.5 - ly / (2.0 * soft), 0.0, 1.0)\n"
    "        : (ly <= 0.0 ? 1.0 : 0.0);\n"
    "  } else {\n"
    "    if (t0.x < 0.5) {\n"
    "      vec4 t3 = gg_wt (row, 3.0);\n"
    "      float ax = max (abs (lx) - t1.z, 0.0), ay = max (abs (ly) - t1.w, 0.0);\n"
    "      float sx = lx < 0.0 ? t3.z : t3.w, sy = ly < 0.0 ? t3.x : t3.y;\n"
    "      ax = ax > 0.0 ? (sx > 1e-6 ? ax / sx : 1.0) : 0.0;\n"
    "      ay = ay > 0.0 ? (sy > 1e-6 ? ay / sy : 1.0) : 0.0;\n"
    "      d = sqrt (ax * ax + ay * ay);\n"
    "      soft = 1.0;\n"
    "    } else if (t0.x < 1.5) {\n"
    "      float qx = lx / max (t1.z, 1e-6), qy = ly / max (t1.w, 1e-6);\n"
    "      d = max (0.0, (sqrt (qx * qx + qy * qy) - 1.0) * sqrt (t1.z * t1.w));\n"
    "    } else {\n"
    "      int n = int (t2.z + 0.5);\n"
    "      if (n < 3) return 0.0;\n"
    "      bool inside = false;\n"
    "      float md = 1e30;\n"
    "      int jl = n - 1;\n"
    "      vec4 tj = gg_wt (row, float (GG_WIN_HEAD + jl / 2));\n"
    "      vec2 pj = (jl - 2 * (jl / 2)) == 0 ? tj.xy : tj.zw;\n"
    "      for (int i = 0; i < GG_MAX_WINDOW_POINTS; i++) {\n"
    "        if (i >= n) break;\n"
    "        vec4 ti = gg_wt (row, float (GG_WIN_HEAD + i / 2));\n"
    "        vec2 pa = (i - 2 * (i / 2)) == 0 ? ti.xy : ti.zw;\n"
    "        if ((pa.y > ly) != (pj.y > ly)\n"
    "            && lx < (pj.x - pa.x) * (ly - pa.y) / (pj.y - pa.y) + pa.x)\n"
    "          inside = !inside;\n"
    "        md = min (md, gg_mseg (vec2 (lx, ly), pa, pj));\n"
    "        pj = pa;\n"
    "      }\n"
    "      float sin1 = gg_wt (row, 3.0).x;\n"
    "      d = (inside ? -md : md) + sin1;\n"
    "      soft = soft + sin1;\n"
    "    }\n"
    "    w = d <= 0.0 ? 1.0 : (soft > 1e-6 ? max (0.0, 1.0 - d / soft) : 0.0);\n"
    "  }\n"
    "  if (t0.y > 0.5) w = 1.0 - w;\n"
    "  return w * t0.z;\n"
    "}\n"
    "#endif\n"
    "float gg_matte_qual (vec3 c)\n"
    "{\n"
    "  float q = clamp ((gg_mqual (c) - m_clip.x) * m_clip.y, 0.0, 1.0);\n"
    "  return m_inv > 0.5 ? 1.0 - q : q;\n"
    "}\n"
    "float gg_matte (vec3 c, vec2 uv)\n"
    "{\n"
    "  float k = 1.0;\n"
    "  if (m_qual > 0.5) k = gg_matte_qual (c);\n"
    "#ifdef HAVE_MATTE\n"
    "  if (m_nwin > 0.5) {\n"
    "    float o = 1.0;\n"
    "    for (int i = 0; i < GG_MAX_WINDOWS; i++) {\n"
    "      if (float (i) >= m_nwin) break;\n"
    "      o *= 1.0 - gg_mwin (m_row0 + float (i), uv);\n"
    "    }\n"
    "    k *= 1.0 - o;\n"
    "  }\n"
    "#endif\n"
    "  return k * gg_mobj (uv);\n"
    "}\n";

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
    "uniform float curvem;\n"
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
    "  if (gp_usemix > 0.5) y = gcc_grade_mix (y);\n"
    "  vec3 yc = y;\n"
    "  y = clamp (y, 0.0, 1.0);\n"
    "  if (usecurves > 0.5) {\n"
    "    y = gcc_grade_curves (curves, curvev, curvem, y);\n"
    "  }\n"
    "  if (gp_useclip > 0.5) y = gcc_grade_clip (y, yc);\n"
    "  return y;\n"
    "}\n"
    /* the key made by GG_OP_KEY (in2) instead of the matte here */
    "uniform float m_ext;\n"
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
    "vec3 gg_layerf (vec3 b, vec3 s)\n"
    "{\n"
    "  vec3 f;\n"
    "  if (mode > 10.5 && mode < 11.5) f = gg_setlum (s, gg_lum (b));\n"  /* color */
    "  else if (mode > 11.5) f = gg_setlum (b, gg_lum (s));\n"           /* luminosity */
    "  else f = vec3 (gg_blend1 (b.r, s.r), gg_blend1 (b.g, s.g),\n"
    "                 gg_blend1 (b.b, s.b));\n"
    "  return f;\n"
    "}\n"
    "vec3 gg_layer (vec3 b, vec3 s) { return b + (gg_layerf (b, s) - b) * opacity; }\n"
    "vec4 gg_over (vec4 b, vec4 s)\n"
    "{\n"
    "  float c = opacity * s.a, a = b.a + c - b.a * c;\n"
    "  vec3 f = gg_layerf (b.rgb, s.rgb);\n"
    "  return a > 0.0 ? vec4 ((c * (s.rgb + (f - s.rgb) * b.a)\n"
    "                          + (1.0 - c) * b.a * b.rgb) / a, a) : vec4 (0.0);\n"
    "}\n"
    /* Mid/Detail: documented in gstgradegraphcommon.h, C twins there and in
     * gstcsgradegraph.c. md_step: one grid cell (MD_DOWN) or one step in the
     * blur's direction, in texture coordinates */
    "uniform float md_k;\n"
    "uniform vec2 md_step;\n"
    "uniform float md_w[7];\n"
    "vec3 gg_middetail (vec3 c, float b)\n"
    "{\n"
    "  float d = gg_lum (c) - b;\n"
    "  d = d / (1.0 + 4.0 * abs (d));\n"
    "  d = md_k * (4.0 * b * (1.0 - b)) * d;\n"
    "  return clamp (c + vec3 (d), 0.0, 1.0);\n"
    "}\n"
    "float gg_md_down (void)\n"
    "{\n"
    "  float s = 0.0;\n"
    "  for (int j = 0; j < 8; j++)\n"
    "    for (int i = 0; i < 8; i++)\n"
    "      s += gg_lum (TEX2D (tex, v_texcoord + ((vec2 (float (i), float (j))\n"
    "          + 0.5) / 8.0 - 0.5) * md_step).rgb);\n"
    "  return s / 64.0;\n"
    "}\n"
    "float gg_md_blur (float c)\n"
    "{\n"
    "  float s = c * md_w[0];\n"
    "  for (int i = 1; i < 7; i++)\n"
    "    s += (TEX2D (tex, v_texcoord + md_step * float (i)).r\n"
    "        + TEX2D (tex, v_texcoord - md_step * float (i)).r) * md_w[i];\n"
    "  return s;\n"
    "}\n"
    /* Key Mixer: gg_kmix () */
    "float gg_kmix (float acc, float v, float code)\n"
    "{\n"
    "  if (code > 3.5) { v = 1.0 - v; code -= 4.0; }\n"
    "  if (code > 1.5) return acc * v;\n"
    "  if (code > 0.5) return acc * (1.0 - v);\n"
    "  return 1.0 - (1.0 - acc) * (1.0 - v);\n"
    "}\n"
    "vec3 gg_finish (vec3 x, vec3 y)\n"
    "{\n"
    "  if (mode > 0.5) y = gg_layer (x, y);\n"
    "  if (m_ext > 0.5) y = x + (y - x) * TEX2D (in2, v_texcoord).r;\n"
    "  else if (m_on > 0.5) y = x + (y - x) * gg_matte (x, v_texcoord);\n"
    "  return y;\n"
    "}\n"
    "void main (void)\n"
    "{\n"
    "  vec4 c0 = TEX2D (tex, v_texcoord);\n"
    "  vec3 y = c0.rgb;\n"
    "  if (op < 0.5) {\n"
    "    if (nin > 1.5) y = gg_middetail (y, TEX2D (in1, v_texcoord).r);\n"
    "    y = gg_corrector (y);\n"
    "    y = gg_finish (c0.rgb, y);\n"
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
    "    if (w[0] > 0.5) {\n"                               /* with alphas */
    "      if (nin > 1.5) c0 = gg_over (c0, TEX2D (in1, v_texcoord));\n"
    "      if (nin > 2.5) c0 = gg_over (c0, TEX2D (in2, v_texcoord));\n"
    "      if (nin > 3.5) c0 = gg_over (c0, TEX2D (in3, v_texcoord));\n"
    "      if (nin > 4.5) c0 = gg_over (c0, TEX2D (in4, v_texcoord));\n"
    "      if (nin > 5.5) c0 = gg_over (c0, TEX2D (in5, v_texcoord));\n"
    "      fragColor = c0;\n"
    "      return;\n"
    "    }\n"
    "    if (nin > 1.5) y = gg_layer (y, TEX2D (in1, v_texcoord).rgb);\n"
    "    if (nin > 2.5) y = gg_layer (y, TEX2D (in2, v_texcoord).rgb);\n"
    "    if (nin > 3.5) y = gg_layer (y, TEX2D (in3, v_texcoord).rgb);\n"
    "    if (nin > 4.5) y = gg_layer (y, TEX2D (in4, v_texcoord).rgb);\n"
    "    if (nin > 5.5) y = gg_layer (y, TEX2D (in5, v_texcoord).rgb);\n"
    "  } else if (op > 8.5) {\n"                                 /* CHANNELS */
    "    if (w[0] > 3.5) {\n"
    "      fragColor = vec4 (c0.rgb, c0.a * TEX2D (in2, v_texcoord).r);\n"
    "      return;\n"
    "    }\n"
    "    if (w[0] > 2.5)\n"
    "      y = vec3 (c0.r * w[1], TEX2D (in1, v_texcoord).g * w[2],\n"
    "                TEX2D (in2, v_texcoord).b * w[3]);\n"
    "    else y = vec3 (w[0] < 0.5 ? c0.r : w[0] < 1.5 ? c0.g : c0.b);\n"
    "  } else if (op > 7.5) {\n"
    "    float k = w[0] > 3.5 ? 1.0 - c0.r : c0.r;\n"
    "    if (nin > 1.5) k = gg_kmix (k, TEX2D (in1, v_texcoord).r, w[1]);\n"
    "    if (nin > 2.5) k = gg_kmix (k, TEX2D (in2, v_texcoord).r, w[2]);\n"
    "    if (nin > 3.5) k = gg_kmix (k, TEX2D (in3, v_texcoord).r, w[3]);\n"
    "    if (nin > 4.5) k = gg_kmix (k, TEX2D (in4, v_texcoord).r, w[4]);\n"
    "    if (nin > 5.5) k = gg_kmix (k, TEX2D (in5, v_texcoord).r, w[5]);\n"
    "    y = vec3 (k);\n"
    "  } else if (op > 6.5) {\n"
    "    y = gg_finish (c0.rgb, TEX2D (in1, v_texcoord).rgb);\n"
    "  } else if (op > 5.5) {\n"
    "    y = vec3 (gg_md_blur (c0.r));\n"
    "  } else if (op > 4.5) {\n"
    "    y = vec3 (gg_md_down ());\n"
    "  }\n"
    "  fragColor = vec4 (y, c0.a);\n"
    "}\n";

/* The passes of GG_OP_FX; the C twins are in gstgradefxcommon.h (gg_fx_pixel)
 * and gstcsgradegraph.c. alpha: multiply the input by its alpha / divide the
 * result by it. */
static const gchar *fx_frag_body =
    "uniform sampler2D tex;\n"
    "uniform sampler2D in2;\n"
    "uniform sampler2D noise;\n"
    "uniform float kind;\n"
    "uniform vec2 d;\n"
    "uniform vec2 alpha;\n"
    "uniform vec4 p;\n"
    "uniform vec4 p2;\n"
    "uniform float g[11];\n"
    "vec4 fx_at (vec2 uv)\n"
    "{\n"
    "  vec4 c = TEX2D (tex, uv);\n"
    "  if (alpha.x > 0.5) c.rgb *= c.a;\n"
    "  return c;\n"
    "}\n"
    /* between the texels: the premultiplied ones are mixed */
    "vec4 fx_lin (vec2 uv)\n"
    "{\n"
    "  if (alpha.x < 0.5) return TEX2D (tex, uv);\n"
    "  vec2 q = uv / d - 0.5, f = fract (q);\n"
    "  q = (floor (q) + 0.5) * d;\n"
    "  return mix (mix (fx_at (q), fx_at (q + vec2 (d.x, 0.0)), f.x),\n"
    "              mix (fx_at (q + vec2 (0.0, d.y)), fx_at (q + d), f.x), f.y);\n"
    "}\n"
    "float fx_smooth (float x)\n"
    "{\n"
    "  x = clamp (x, 0.0, 1.0);\n"
    "  return x * x * (3.0 - 2.0 * x);\n"
    "}\n"
    "vec4 fx_noise (vec2 at)\n"
    "{\n"
    "  return TEX2D (noise, (mod (at, 256.0) + 0.5) / 256.0);\n"
    "}\n"
    "void main (void)\n"
    "{\n"
    "  vec4 x = fx_at (v_texcoord);\n"
    "  vec4 y = x;\n"
    "  if (kind < 0.5) {\n"                             /* COPY */
    "    y = fx_lin (v_texcoord);\n"
    "  } else if (kind < 1.5) {\n"                      /* GAUSS */
    "    y = x * g[0];\n"
    "    for (int i = 1; i < 11; i++)\n"
    "      y += (fx_at (v_texcoord + d * float (i))\n"
    "          + fx_at (v_texcoord - d * float (i))) * g[i];\n"
    "  } else if (kind < 2.5) {\n"                      /* BRIGHT */
    "    float m = max (max (x.r, x.g), x.b);\n"
    "    y.rgb = x.rgb * (fx_smooth ((m - p.x) / 0.2 + 0.5) * x.a);\n"
    "  } else if (kind < 3.5) {\n"                      /* MOSAIC */
    "    vec2 mid = (floor ((v_texcoord - 0.5) / p.xy + 0.001) + 0.5) * p.xy + 0.5;\n"
    "    y = vec4 (0.0);\n"
    "    for (int j = 0; j < 4; j++)\n"
    "      for (int i = 0; i < 4; i++)\n"
    "        y += fx_lin (mid + ((vec2 (float (i), float (j)) + 0.5) / 4.0 - 0.5) * p.xy);\n"
    "    y /= 16.0;\n"
    "  } else if (kind < 4.5) {\n"                      /* SHARPEN */
    "    float e = dot (vec3 (0.2126, 0.7152, 0.0722),\n"
    "                   x.rgb - TEX2D (in2, v_texcoord).rgb);\n"
    "    e = e > 0.0 ? max (e - p.y, 0.0) : min (e + p.y, 0.0);\n"
    "    y.rgb = x.rgb + vec3 (p.x * e);\n"
    "  } else if (kind < 5.5) {\n"                      /* GLOW */
    "    vec3 b = min (TEX2D (in2, v_texcoord).rgb * p.x, vec3 (1.0));\n"
    "    y.rgb = 1.0 - (1.0 - x.rgb) * (1.0 - b);\n"
    "  } else if (kind < 6.5) {\n"                      /* VIGNETTE */
    "    vec2 q = 2.0 * v_texcoord - 1.0;\n"
    "    float r = sqrt (dot (q, q) * 0.5);\n"
    "    float k = fx_smooth ((r - p.y) / p.z) * p.x;\n"
    "    y.rgb = k > 0.0 ? x.rgb * (1.0 - k) : x.rgb - (1.0 - x.rgb) * k;\n"
    "  } else if (kind > 9.5) {\n"                      /* PICTURE: in2 */
    "    vec2 q = (v_texcoord - p.zw) * p.xy + 0.5;\n"
    "    vec2 k = clamp (min (q, 1.0 - q) * p2.xy + 0.5, 0.0, 1.0);\n"
    "    q = clamp (q, d * 0.5, 1.0 - d * 0.5) / d - 0.5;\n"
    "    vec2 f = fract (q);\n"                          /* (exact on every GPU) */
    "    q = (floor (q) + 0.5) * d;\n"
    "    y = mix (mix (TEX2D (in2, q), TEX2D (in2, q + vec2 (d.x, 0.0)), f.x),\n"
    "             mix (TEX2D (in2, q + vec2 (0.0, d.y)), TEX2D (in2, q + d), f.x), f.y)\n"
    "        * (k.x * k.y * p2.z);\n"
    "  } else if (kind > 8.5) {\n"                      /* PLACE */
    "    vec2 q = v_texcoord - 0.5;\n"
    "    q = vec2 (dot (p.xy, q), dot (p.zw, q)) + 0.5;\n"
    "    vec2 k = clamp (min (q, 1.0 - q) * p2.xy + 0.5, 0.0, 1.0);\n"
    "    y = fx_lin (q) * (k.x * k.y);\n"
    "  } else if (kind > 7.5) {\n"                      /* CROP */
    "    vec2 a = (v_texcoord - p.xy) * p2.xy;\n"
    "    vec2 b = (1.0 - v_texcoord - p.zw) * p2.xy;\n"
    "    y.a = x.a * fx_smooth (a.x) * fx_smooth (a.y) * fx_smooth (b.x) * fx_smooth (b.y);\n"
    "  } else {\n"                                      /* GRAIN */
    "    vec2 at = v_texcoord * p.zw;\n"
    "    vec2 c = floor (at), f = at - c;\n"
    "    c += p2.xy;\n"
    "    vec4 n = mix (mix (fx_noise (c), fx_noise (c + vec2 (1.0, 0.0)), f.x),\n"
    "                  mix (fx_noise (c + vec2 (0.0, 1.0)),\n"
    "                       fx_noise (c + vec2 (1.0, 1.0)), f.x), f.y) - 0.5;\n"
    "    float l = clamp (dot (vec3 (0.2126, 0.7152, 0.0722), x.rgb), 0.0, 1.0);\n"
    "    y.rgb = x.rgb + (vec3 (n.a) + (n.rgb - vec3 (n.a)) * p.y)\n"
    "        * (p.x * (0.3 + 2.8 * l * (1.0 - l)));\n"
    "  }\n"
    "  if (alpha.y > 0.5) y.rgb = y.a > 0.0 ? y.rgb / y.a : vec3 (0.0);\n"
    "  fragColor = y;\n"
    "}\n";

/* The passes of GG_OP_KEY; the C twins are in gstgradekeycommon.h. d: the
 * tap distance in texture coordinates */
static const gchar *key_frag_body =
    "uniform sampler2D tex;\n"
    "uniform sampler2D in2;\n"
    "uniform float kind;\n"
    "uniform vec2 d;\n"
    "uniform vec4 p;\n"
    "uniform float kw[7];\n"
    "uniform vec4 k_in;\n"            /* has key input, gain, offset, invert */
    "uniform vec4 k_own;\n"           /* qual gain, offset, qual mask, in mask */
    "uniform vec2 k_out;\n"
    "float key_lum (vec3 c)\n"
    "{\n"
    "  return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;\n"
    "}\n"
    "float key_median (void)\n"
    "{\n"
    "  float v[9];\n"
    "  float t;\n"
    "  v[0] = TEX2D (tex, v_texcoord + d * vec2 (-1.0, -1.0)).r;\n"
    "  v[1] = TEX2D (tex, v_texcoord + d * vec2 (0.0, -1.0)).r;\n"
    "  v[2] = TEX2D (tex, v_texcoord + d * vec2 (1.0, -1.0)).r;\n"
    "  v[3] = TEX2D (tex, v_texcoord + d * vec2 (-1.0, 0.0)).r;\n"
    "  v[4] = TEX2D (tex, v_texcoord).r;\n"
    "  v[5] = TEX2D (tex, v_texcoord + d * vec2 (1.0, 0.0)).r;\n"
    "  v[6] = TEX2D (tex, v_texcoord + d * vec2 (-1.0, 1.0)).r;\n"
    "  v[7] = TEX2D (tex, v_texcoord + d * vec2 (0.0, 1.0)).r;\n"
    "  v[8] = TEX2D (tex, v_texcoord + d * vec2 (1.0, 1.0)).r;\n"
#define GG_X(a, b) "  t = min (v[" #a "], v[" #b "]); v[" #b "] = max (v[" #a \
    "], v[" #b "]); v[" #a "] = t;\n"
    GG_MEDIAN9 (GG_X)
#undef GG_X
    "  return v[4];\n"
    "}\n"
    "float key_edge (float k)\n"
    "{\n"
    "  float l0 = key_lum (TEX2D (in2, v_texcoord).rgb);\n"
    "  float s = 0.0, ws = 0.0;\n"
    "  for (int i = -6; i < 7; i++) {\n"
    "    vec2 uv = v_texcoord + d * float (i);\n"
    "    float e = (key_lum (TEX2D (in2, uv).rgb) - l0) * 12.5;\n"
    "    float w = exp (-float (i * i) / 18.0 - e * e * 0.5);\n"
    "    s += TEX2D (tex, uv).r * w;\n"
    "    ws += w;\n"
    "  }\n"
    "  return k + (s / ws - k) * p.x;\n"
    "}\n"
    "float key_final (float q)\n"
    "{\n"
    "  float key = 1.0;\n"
    "  float own = 0.0;\n"
    "  if (m_qual > 0.5) {\n"
    "    key = clamp (q * k_own.x + k_own.y, 0.0, 1.0);\n"
    "    own = 1.0;\n"
    "  }\n"
    "#ifdef HAVE_MATTE\n"
    "  if (m_nwin > 0.5) {\n"
    "    float o = 1.0;\n"
    "    for (int i = 0; i < GG_MAX_WINDOWS; i++) {\n"
    "      if (float (i) >= m_nwin) break;\n"
    "      o *= 1.0 - gg_mwin (m_row0 + float (i), v_texcoord);\n"
    "    }\n"
    "    if (m_qual > 0.5 && k_own.z > 0.5) key = 1.0 - (1.0 - key) * o;\n"
    "    else key *= 1.0 - o;\n"
    "    own = 1.0;\n"
    "  }\n"
    "#endif\n"
    "  if (m_obj > 0.5) {\n"
    "    key *= gg_mobj (v_texcoord);\n"
    "    own = 1.0;\n"
    "  }\n"
    "  if (k_in.x > 0.5) {\n"
    "    float i = TEX2D (in2, v_texcoord).r;\n"
    "    if (k_in.w > 0.5) i = 1.0 - i;\n"
    "    i = clamp (i * k_in.y + k_in.z, 0.0, 1.0);\n"
    "    if (k_own.w > 0.5 && own > 0.5) key = 1.0 - (1.0 - key) * (1.0 - i);\n"
    "    else key *= i;\n"
    "  }\n"
    "  return clamp (key * k_out.x + k_out.y, 0.0, 1.0);\n"
    "}\n"
    "void main (void)\n"
    "{\n"
    "  vec4 c = TEX2D (tex, v_texcoord);\n"
    "  float k = c.r;\n"
    "  if (kind < 0.5) {\n"
    "    vec3 s = c.rgb * kw[0];\n"
    "    for (int i = 1; i < 7; i++)\n"
    "      s += (TEX2D (tex, v_texcoord + d * float (i)).rgb\n"
    "          + TEX2D (tex, v_texcoord - d * float (i)).rgb) * kw[i];\n"
    "    fragColor = vec4 (s, 1.0);\n"
    "    return;\n"
    "  } else if (kind < 1.5) {\n"
    "    k = gg_matte_qual (c.rgb);\n"
    "  } else if (kind < 2.5) {\n"
    "    k = k + (key_median () - k) * p.x;\n"
    "  } else if (kind < 3.5) {\n"
    "    float b = TEX2D (in2, v_texcoord).r;\n"
    "    if (p.x > 0.0) k = k * clamp (2.0 * b / p.x - 1.0, 0.0, 1.0);\n"
    "    if (p.y > 0.0) k = 1.0 - (1.0 - k)\n"
    "        * clamp (2.0 * (1.0 - b) / p.y - 1.0, 0.0, 1.0);\n"
    "  } else if (kind < 4.5) {\n"
    "    float a = TEX2D (tex, v_texcoord + d).r;\n"
    "    float b = TEX2D (tex, v_texcoord - d).r;\n"
    "    k = p.x > 0.0 ? max (k, max (a, b)) : min (k, min (a, b));\n"
    "  } else if (kind < 5.5) {\n"
    "    k = p.x > 0.0 ? min (1.0, k * (1.0 + p.x))\n"
    "        : 1.0 - min (1.0, (1.0 - k) * (1.0 - p.x));\n"
    "  } else if (kind < 6.5) {\n"
    "    float l = key_lum (TEX2D (in2, v_texcoord).rgb);\n"
    "    float s = max (0.0, 1.0 - 2.0 * l), h = max (0.0, 2.0 * l - 1.0);\n"
    "    k = k * (p.x * s + p.y * (1.0 - s - h) + p.z * h);\n"
    "  } else if (kind < 7.5) {\n"
    "    k = key_edge (k);\n"
    "  } else {\n"
    "    k = key_final (k);\n"
    "  }\n"
    "  fragColor = vec4 (vec3 (k), 1.0);\n"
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
gst_gl_grade_graph_build_shader (GstGLContext * context, const gchar * body,
    gboolean * have_lut, gboolean * have_matte, GError ** error)
{
  GstGLSLVersion version;
  GstGLSLProfile profile;
  const gchar *vert_src, *frag_prologue, *version_line;
  const gchar *frag_precision = "";
  const gchar *lut_define = "#define HAVE_LUT 1\n";
  gchar *frag, *vert, *matte_define;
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
  /* window parameters live in a float texture: GL 3 / GLES 3 */
  *have_matte = gst_gl_context_check_gl_version (context,
      GST_GL_API_OPENGL | GST_GL_API_OPENGL3, 3, 0)
      || gst_gl_context_check_gl_version (context, GST_GL_API_GLES2, 3, 0);
  matte_define = *have_matte ? g_strdup_printf ("#define HAVE_MATTE 1\n"
      "#define GG_WIN_TEXW %d.0\n#define GG_WIN_HEAD %d\n"
      "#define GG_MAX_WINDOWS %d\n#define GG_MAX_WINDOW_POINTS %d\n"
      "#define GG_Q3_MAX %d\n",
      GG_WIN_TEXW, GG_WIN_HEAD, GG_MAX_WINDOWS, GG_MAX_WINDOW_POINTS,
      GCC_Q3_MAX)
      : g_strdup ("");

  vert = g_strconcat (version_line, vert_src, NULL);
  frag = g_strconcat (version_line, frag_precision, lut_define, matte_define,
      frag_prologue, graph_matte_glsl, body, NULL);
  g_free (matte_define);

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

/* Drops the pictures that no node of `keep` (NULL: none) shows. */
static void
gst_gl_grade_graph_free_pics (GstGLGradeGraph * self, const GstGLFuncs * gl,
    GgGraph * keep)
{
  for (guint i = 0; i < self->pics->len;) {
    GlPic *e = &g_array_index (self->pics, GlPic, i);
    gboolean used = FALSE;
    for (gint n = 0; keep && n < keep->n_nodes && !used; n++)
      used = keep->nodes[n].pic == e->pic;
    if (used) {
      i++;
      continue;
    }
    if (e->tex && gl)
      gl->DeleteTextures (1, &e->tex);
    gcc_picture_unref (e->pic);
    g_array_remove_index_fast (self->pics, i);
  }
}

static guint
gst_gl_grade_graph_pic_tex (GstGLGradeGraph * self, const GstGLFuncs * gl,
    GccPicture * pic, gint level)
{
  const GccPicLevel *l = &pic->lev[level];
  GlPic e = { NULL, level, 0 };
  for (guint i = 0; i < self->pics->len; i++) {
    const GlPic *h = &g_array_index (self->pics, GlPic, i);
    if (h->pic == pic && h->level == level)
      return h->tex;
  }
  gl->GenTextures (1, &e.tex);
  gl->ActiveTexture (GL_TEXTURE3);
  gl->BindTexture (GL_TEXTURE_2D, e.tex);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  gl->PixelStorei (GL_UNPACK_ALIGNMENT, 4);
  gl->TexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, l->w, l->h, 0, GL_RGBA,
      GL_UNSIGNED_BYTE, l->px);
  e.pic = gcc_picture_ref (pic);
  g_array_append_val (self->pics, e);
  return e.tex;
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
            GCC_GRADE_TABLE_BYTES);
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

  /* window rows of every corrector matte, one row per window */
  self->matte_rows = 0;
  if (g->n_win_rows > 0 && self->have_matte_shader) {
    gfloat *data = g_malloc0 (sizeof (gfloat) * 4 * GG_WIN_TEXW *
        g->n_win_rows);
    for (gint i = 0; i < g->n_nodes; i++) {
      const GgMatte *m = &g->nodes[i].matte;
      for (gint w = 0; w < m->n_win; w++)
        memcpy (data + (gsize) 4 * GG_WIN_TEXW * (m->win_row + w),
            m->win[w].t, sizeof (m->win[w].t));
      if (m->qual == 3)
        memcpy (data + (gsize) 4 * GG_WIN_TEXW * (m->win_row + m->n_win),
            m->q3.s, sizeof (gfloat) * 4 * m->q3.n);
    }
    if (!self->matte_tex)
      gl->GenTextures (1, &self->matte_tex);
    gl->ActiveTexture (GL_TEXTURE8);
    gl->BindTexture (GL_TEXTURE_2D, self->matte_tex);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl->PixelStorei (GL_UNPACK_ALIGNMENT, 4);
    gl->TexImage2D (GL_TEXTURE_2D, 0, GCS_GL_RGBA32F, GG_WIN_TEXW,
        g->n_win_rows, 0, GL_RGBA, GL_FLOAT, data);
    gl->BindTexture (GL_TEXTURE_2D, 0);
    gl->ActiveTexture (GL_TEXTURE0);
    g_free (data);
    self->matte_rows = g->n_win_rows;
  } else if (g->n_win_rows > 0 && !self->matte_unsupported_logged) {
    self->matte_unsupported_logged = TRUE;
    g_warning ("gccgradegraph: no float textures in this GL context (GL/GLES "
        "below 3.0); the grade's windows and 3D qualifiers are ignored");
  }

  gst_gl_grade_graph_free_pics (self, gl, g);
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

/* The object masks of this frame as textures. */
static void
gst_gl_grade_graph_upload_objs (GstGLGradeGraph * self, GstGLContext * context,
    GgGraph * g)
{
  const GstGLFuncs *gl = context->gl_vtable;

  for (guint i = 0; i < self->objs->len; i++)
    g_array_index (self->objs, GlObj, i).used = FALSE;
  for (gint pass = 0; pass < 2; pass++)
    for (gint n = 0; n < g->n_nodes; n++) {
      GgObj *o = g->nodes[n].matte.obj;
      GlObj *e = NULL;
      if (!o || !o->field || !self->have_matte_shader)
        continue;
      /* first those that are there already, then the others in place of
       * what this frame does not need */
      for (guint i = 0; i < self->objs->len && !e; i++) {
        GlObj *c = &g_array_index (self->objs, GlObj, i);
        if (c->field == o->field) {
          c->used = TRUE;
          e = c;
        }
      }
      if (e || pass == 0)
        continue;
      for (guint i = 0; i < self->objs->len && !e; i++)
        if (!g_array_index (self->objs, GlObj, i).used)
          e = &g_array_index (self->objs, GlObj, i);
      if (!e) {
        GlObj c = { NULL, 0, FALSE };
        gl->GenTextures (1, &c.tex);
        g_array_append_val (self->objs, c);
        e = &g_array_index (self->objs, GlObj, self->objs->len - 1);
      }
      gcc_obj_field_unref (e->field);
      e->field = gcc_obj_field_ref (o->field);
      e->used = TRUE;
      gl->ActiveTexture (GL_TEXTURE9);
      gl->BindTexture (GL_TEXTURE_2D, e->tex);
      gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      gl->PixelStorei (GL_UNPACK_ALIGNMENT, 1);
      gl->TexImage2D (GL_TEXTURE_2D, 0, GL_R8, e->field->w, e->field->h, 0,
          GL_RED, GL_UNSIGNED_BYTE, e->field->v);
      gl->PixelStorei (GL_UNPACK_ALIGNMENT, 4);
      gl->BindTexture (GL_TEXTURE_2D, 0);
      gl->ActiveTexture (GL_TEXTURE0);
    }
}

static void
gst_gl_grade_graph_free_objs (GstGLGradeGraph * self, const GstGLFuncs * gl)
{
  for (guint i = 0; i < self->objs->len; i++) {
    GlObj *e = &g_array_index (self->objs, GlObj, i);
    if (e->tex && gl)
      gl->DeleteTextures (1, &e->tex);
    gcc_obj_field_unref (e->field);
  }
  g_array_set_size (self->objs, 0);
  gg_obj_cache_clear (&self->obj_cache);
}

/* A pool of w x h intermediate textures in *pool (re-made on a size change). */
static gboolean
gst_gl_grade_graph_ensure_pool (GstGLGradeGraph * self,
    GstGLContext * context, gint w, gint h, GstBufferPool ** pool, gint * pw,
    gint * ph)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  GstStructure *config;

  if (*pool && *pw == w && *ph == h)
    return TRUE;
  if (*pool) {
    gst_buffer_pool_set_active (*pool, FALSE);
    gst_object_unref (*pool);
    *pool = NULL;
  }
  if (!filter->out_caps)
    return FALSE;
  {
    /* 16-bit intermediates where the context can render to RGBA16 */
    const gboolean deep = gst_gl_format_is_supported (context, GST_GL_RGBA16);
    GstVideoInfo vi;
    GstCaps *caps = gst_caps_copy (filter->out_caps);
    gst_caps_set_simple (caps, "format", G_TYPE_STRING,
        deep ? "RGBA64_LE" : "RGBA", "width", G_TYPE_INT, w, "height",
        G_TYPE_INT, h, NULL);
    if (!deep && !self->shallow_logged) {
      self->shallow_logged = TRUE;
      g_warning ("gccgradegraph: this GL context cannot render to RGBA16; "
          "the grade's intermediate results are 8-bit");
    }
    if (!gst_video_info_from_caps (&vi, caps)) {
      gst_caps_unref (caps);
      return FALSE;
    }
    *pool = gst_gl_buffer_pool_new (context);
    config = gst_buffer_pool_get_config (*pool);
    gst_buffer_pool_config_set_params (config, caps,
        GST_VIDEO_INFO_SIZE (&vi), 0, 0);
    gst_caps_unref (caps);
  }
  if (!gst_buffer_pool_set_config (*pool, config)
      || !gst_buffer_pool_set_active (*pool, TRUE)) {
    gst_object_unref (*pool);
    *pool = NULL;
    return FALSE;
  }
  *pw = w;
  *ph = h;
  return TRUE;
}

/* m_qual: the 3d qualifier's samples are in the window texture */
static gint
gst_gl_grade_graph_qual (GstGLGradeGraph * self, const GgMatte * m)
{
  return m->qual == 3 && self->matte_rows <= 0 ? 0 : m->qual;
}

static void
gst_gl_grade_graph_set_matte_uniforms (GstGLGradeGraph * self,
    const GstGLFuncs * gl, GstGLShader * sh, const GgNode * n)
{
  const GgMatte *m = &n->matte;
  const gboolean win = m->n_win > 0 && self->matte_rows > 0;
  const GstVideoInfo *oi = &GST_GL_FILTER (self)->out_info;
  const gint qual = gst_gl_grade_graph_qual (self, m);
  gst_gl_shader_set_uniform_1f (sh, "m_qual", (gfloat) qual);
  gst_gl_shader_set_uniform_1f (sh, "m_inv", m->invert ? 1.0f : 0.0f);
  if (qual == 3) {
    const GccQ3 *q = &m->q3;
    gst_gl_shader_set_uniform_4f (sh, "m_r0", q->tol, q->lo, q->hi, q->ls);
    gst_gl_shader_set_uniform_4f (sh, "m_r1", q->hs, (gfloat) q->mode,
        (gfloat) q->n, (gfloat) (m->win_row + m->n_win));
  } else {
    gst_gl_shader_set_uniform_4fv (sh, "m_r0", 1, m->row[0].r);
    gst_gl_shader_set_uniform_4fv (sh, "m_r1", 1, m->row[1].r);
  }
  gst_gl_shader_set_uniform_4fv (sh, "m_r2", 1, m->row[2].r);
  gst_gl_shader_set_uniform_3f (sh, "m_rowon",
      m->row[0].on ? 1.0f : 0.0f, m->row[1].on ? 1.0f : 0.0f,
      m->row[2].on ? 1.0f : 0.0f);
  gst_gl_shader_set_uniform_2f (sh, "m_clip", m->clip_lo, m->clip_k);
  gst_gl_shader_set_uniform_1f (sh, "m_nwin", win ? (gfloat) m->n_win :
      0.0f);
  gst_gl_shader_set_uniform_1f (sh, "m_row0", (gfloat) m->win_row);
  gst_gl_shader_set_uniform_1f (sh, "m_texh",
      (gfloat) MAX (self->matte_rows, 1));
  gst_gl_shader_set_uniform_1f (sh, "m_ar",
      (gfloat) GST_VIDEO_INFO_WIDTH (oi) /
      (gfloat) MAX (GST_VIDEO_INFO_HEIGHT (oi), 1));
  if (win || qual == 3) {
    gl->ActiveTexture (GL_TEXTURE8);
    gl->BindTexture (GL_TEXTURE_2D, self->matte_tex);
    gst_gl_shader_set_uniform_1i (sh, "mwin", 8);
  }
  gst_gl_shader_set_uniform_1f (sh, "m_obj", !m->obj ? 0.0f
      : !m->obj->field ? 3.0f : m->obj->invert ? 2.0f : 1.0f);
  if (m->obj && m->obj->field) {
    const GccObjField *f = m->obj->field;
    for (guint i = 0; i < self->objs->len; i++)
      if (g_array_index (self->objs, GlObj, i).field == f) {
        gl->ActiveTexture (GL_TEXTURE9);
        gl->BindTexture (GL_TEXTURE_2D, g_array_index (self->objs, GlObj,
                i).tex);
        gst_gl_shader_set_uniform_1i (sh, "mobj", 9);
      }
    gst_gl_shader_set_uniform_4f (sh, "m_objr", f->x0, f->y0, f->kx, f->ky);
    gst_gl_shader_set_uniform_4fv (sh, "m_objm", 1, m->obj->m);
  }
}

/* gg_finish (): the corrector's composite mode and matte; on = FALSE: neither
 * (they come after the node's LUT). key: the node's key is in in2, else its matte is computed in the pass */
static void
gst_gl_grade_graph_set_finish_uniforms (GstGLGradeGraph * self,
    const GstGLFuncs * gl, const GgNode * n, gboolean on, gboolean key)
{
  GstGLShader *sh = self->shader;
  const gboolean win = n->matte.n_win > 0 && self->matte_rows > 0;
  gst_gl_shader_set_uniform_1f (sh, "m_ext", on && key ? 1.0f : 0.0f);
  gst_gl_shader_set_uniform_1f (sh, "m_on", on && !key
      && (gst_gl_grade_graph_qual (self, &n->matte) > 0 || win
          || (n->matte.obj && self->have_matte_shader)) ? 1.0f : 0.0f);
  gst_gl_grade_graph_set_matte_uniforms (self, gl, sh, n);
  gst_gl_shader_set_uniform_1f (sh, "mode", on ? (gfloat) n->mode : 0.0f);
  gst_gl_shader_set_uniform_1f (sh, "opacity", 1.0f);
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
      gst_gl_shader_set_uniform_1f (sh, "curvem", n->curve_row >= 0 ?
          ((gfloat) n->curve_row + 1.5f) / (gfloat) MAX (g->n_curve_rows, 1) :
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
      gst_gl_shader_set_uniform_1f (sh, "md_k", n->md);
      gst_gl_grade_graph_set_finish_uniforms (self, gl, n, !n->deferred,
          op->key >= 0);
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
    case GG_OP_CHANNELS:
      gst_gl_shader_set_uniform_1fv (sh, "w", GG_MAX_IN, op->w);
      break;
    case GG_OP_KEYMIX:
      for (gint i = 0; i < op->n_in; i++)
        w[i] = op->w[i];
      gst_gl_shader_set_uniform_1fv (sh, "w", GG_MAX_IN, w);
      break;
    case GG_OP_MEDIA:
    case GG_OP_FX:             /* their own shaders: run_fx (), run_key () */
    case GG_OP_KEY:
      break;
    case GG_OP_COMPOSITE:
      gst_gl_grade_graph_set_finish_uniforms (self, gl, n, TRUE,
          op->key >= 0);
      break;
    case GG_OP_MD_DOWN:
      gst_gl_shader_set_uniform_2f (sh, "md_step", 1.0f / (gfloat) self->md_w,
          1.0f / (gfloat) self->md_h);
      break;
    case GG_OP_MD_BLUR_H:
    case GG_OP_MD_BLUR_V:{
      gfloat mw[GG_MD_RADIUS + 1];
      gg_md_weights (mw);
      gst_gl_shader_set_uniform_1fv (sh, "md_w", GG_MD_RADIUS + 1, mw);
      gst_gl_shader_set_uniform_2f (sh, "md_step",
          op->kind == GG_OP_MD_BLUR_H ? 1.0f / (gfloat) self->md_w : 0.0f,
          op->kind == GG_OP_MD_BLUR_V ? 1.0f / (gfloat) self->md_h : 0.0f);
      break;
    }
  }
}

/* A picture of w x h for a pass of an effect. */
static GstBuffer *
gst_gl_grade_graph_fx_buffer (GstGLGradeGraph * self, GstGLContext * context,
    gint w, gint h)
{
  GstBuffer *b = NULL;
  GstBufferPool *pool = NULL;
  if (w == self->pool_w && h == self->pool_h) {
    pool = self->pool;
  } else {
    FxPool *f = &self->fx_pools[0];
    for (gint i = 0; i < FX_POOLS && !pool; i++) {
      FxPool *p = &self->fx_pools[i];
      if (p->pool && p->w == w && p->h == h) {
        f = p;
        pool = p->pool;
      } else if (!p->pool ? f->pool != NULL : f->pool && p->used < f->used) {
        f = p;                  /* a free place, else the one not used longest */
      }
    }
    if (!pool && gst_gl_grade_graph_ensure_pool (self, context, w, h, &f->pool,
            &f->w, &f->h))
      pool = f->pool;
    f->used = self->fx_frame;
  }
  if (!pool || gst_buffer_pool_acquire_buffer (pool, &b, NULL) != GST_FLOW_OK)
    return NULL;
  return b;
}

/* GG_OP_FX: the passes of one effect (gstgradefxcommon.h) into out; or
 * GG_OP_MEDIA (fx NULL): the picture of `media`. */
static gboolean
gst_gl_grade_graph_run_fx (GstGLGradeGraph * self, GstGLContext * context,
    const GgFx * fx, const GgNode * media, GstGLMemory * img,
    GstGLMemory * out)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  const GstGLFuncs *gl = context->gl_vtable;
  GgFxPass passes[GG_FX_MAX_PASSES];
  gint last[GG_FX_MAX_PASSES];
  GstBuffer *bufs[GG_FX_MAX_PASSES] = { NULL };
  gboolean ok = TRUE;
  guint pic_tex = 0;
  gint np;

  if (!self->fx_shader) {
    gboolean lut, matte;
    GError *err = NULL;
    self->fx_shader = gst_gl_grade_graph_build_shader (context, fx_frag_body,
        &lut, &matte, &err);
    if (!self->fx_shader) {
      g_warning ("gccgradegraph: the effect shader does not compile: %s",
          err ? err->message : "unknown");
      g_clear_error (&err);
      return FALSE;
    }
  }
  if (!self->noise_tex) {
    gl->GenTextures (1, &self->noise_tex);
    gl->ActiveTexture (GL_TEXTURE4);
    gl->BindTexture (GL_TEXTURE_2D, self->noise_tex);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    gl->TexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, GG_NOISE_N, GG_NOISE_N, 0,
        GL_RGBA, GL_UNSIGNED_BYTE, gg_fx_noise ());
  }
  self->fx_frame++;
  if (fx) {
    np = gg_fx_passes (fx, GST_VIDEO_INFO_WIDTH (&filter->out_info),
        GST_VIDEO_INFO_HEIGHT (&filter->out_info), self->time, passes);
  } else {
    np = 1;
    pic_tex = gst_gl_grade_graph_pic_tex (self, gl, media->pic,
        gg_media_pass (media, GST_VIDEO_INFO_WIDTH (&filter->out_info),
            GST_VIDEO_INFO_HEIGHT (&filter->out_info), &passes[0]));
  }
  gg_fx_last_use (passes, np, last);
  for (gint i = 0; i < np && ok; i++) {
    const GgFxPass *p = &passes[i];
    GstGLShader *sh = self->fx_shader;
    GstGLMemory *src[2] = { img, img }, *target = out;
    GstMapInfo map;
    for (gint s = 0; s < 2; s++) {
      const gint from = s ? p->in2 : p->in;
      if (from >= 0)
        src[s] = (GstGLMemory *) gst_buffer_peek_memory (bufs[from], 0);
    }
    if (i < np - 1) {
      bufs[i] = gst_gl_grade_graph_fx_buffer (self, context, p->w, p->h);
      if (!bufs[i]) {
        ok = FALSE;
        break;
      }
      target = (GstGLMemory *) gst_buffer_peek_memory (bufs[i], 0);
    }
    gst_gl_shader_use (sh);
    gst_gl_shader_set_uniform_1i (sh, "in2", 3);
    gst_gl_shader_set_uniform_1i (sh, "noise", 4);
    gst_gl_shader_set_uniform_1f (sh, "kind", (gfloat) p->kind);
    gst_gl_shader_set_uniform_2f (sh, "d", p->dx, p->dy);
    gst_gl_shader_set_uniform_2f (sh, "alpha", p->prem, p->unprem);
    gst_gl_shader_set_uniform_4fv (sh, "p", 1, p->p);
    gst_gl_shader_set_uniform_4fv (sh, "p2", 1, p->p + 4);
    gst_gl_shader_set_uniform_1fv (sh, "g", GG_FX_TAPS + 1, p->g);
    gl->ActiveTexture (GL_TEXTURE3);
    gl->BindTexture (GL_TEXTURE_2D, pic_tex ? pic_tex :
        gst_gl_memory_get_texture_id (src[1]));
    gl->ActiveTexture (GL_TEXTURE4);
    gl->BindTexture (GL_TEXTURE_2D, self->noise_tex);
    if (target != out && !gst_memory_map ((GstMemory *) target, &map,
            GST_MAP_WRITE | GST_MAP_GL)) {
      ok = FALSE;
      break;
    }
    gst_gl_filter_render_to_target_with_shader (filter, src[0], target, sh);
    if (target != out)
      gst_memory_unmap ((GstMemory *) target, &map);
    for (gint s = 0; s < 2; s++) {
      const gint from = s ? p->in2 : p->in;
      if (from >= 0 && last[from] == i)
        gst_clear_buffer (&bufs[from]);
    }
  }
  for (gint i = 0; i < np; i++)
    gst_clear_buffer (&bufs[i]);
  return ok;
}

/* GG_OP_KEY: the passes of a node's key (gstgradekeycommon.h) into out. */
static gboolean
gst_gl_grade_graph_run_key (GstGLGradeGraph * self, GstGLContext * context,
    const GgNode * n, GstGLMemory * img, GstGLMemory * kin, GstGLMemory * out)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  const GstGLFuncs *gl = context->gl_vtable;
  const gint w = GST_VIDEO_INFO_WIDTH (&filter->out_info);
  const gint h = GST_VIDEO_INFO_HEIGHT (&filter->out_info);
  const GgKey *k = &n->key;
  GgKeyPass passes[GG_KEY_MAX_PASSES];
  gint last[GG_KEY_MAX_PASSES];
  GstBuffer *bufs[GG_KEY_MAX_PASSES] = { NULL };
  gboolean ok = TRUE;
  gint np;

  if (!self->key_shader) {
    gboolean lut, matte;
    GError *err = NULL;
    self->key_shader = gst_gl_grade_graph_build_shader (context, key_frag_body,
        &lut, &matte, &err);
    if (!self->key_shader) {
      g_warning ("gccgradegraph: the key shader does not compile: %s",
          err ? err->message : "unknown");
      g_clear_error (&err);
      return FALSE;
    }
  }
  np = gg_key_passes (&n->matte, k, kin != NULL, w, h, passes);
  gg_key_last_use (passes, np, last);
  for (gint i = 0; i < np && ok; i++) {
    const GgKeyPass *p = &passes[i];
    GstGLShader *sh = self->key_shader;
    GstGLMemory *src[2] = { img, img }, *target = out;
    GstMapInfo map;
    for (gint s = 0; s < 2; s++) {
      const gint from = s ? p->in2 : p->in;
      if (from >= 0)
        src[s] = (GstGLMemory *) gst_buffer_peek_memory (bufs[from], 0);
      else if (from == GG_KIN_KEY)
        src[s] = kin;
    }
    if (i < np - 1) {
      if (gst_buffer_pool_acquire_buffer (self->pool, &bufs[i], NULL)
          != GST_FLOW_OK || !bufs[i]) {
        ok = FALSE;
        break;
      }
      target = (GstGLMemory *) gst_buffer_peek_memory (bufs[i], 0);
    }
    gst_gl_shader_use (sh);
    gst_gl_shader_set_uniform_1i (sh, "in2", 3);
    gst_gl_shader_set_uniform_1f (sh, "kind", (gfloat) p->kind);
    gst_gl_shader_set_uniform_2f (sh, "d", (gfloat) p->dx / (gfloat) w,
        (gfloat) p->dy / (gfloat) h);
    gst_gl_shader_set_uniform_4fv (sh, "p", 1, p->p);
    gst_gl_shader_set_uniform_1fv (sh, "kw", GG_BLUR_TAPS + 1, p->w);
    if (p->kind == GG_KP_QUAL || p->kind == GG_KP_FINAL)
      gst_gl_grade_graph_set_matte_uniforms (self, gl, sh, n);
    if (p->kind == GG_KP_FINAL) {
      gst_gl_shader_set_uniform_4f (sh, "k_in", kin ? 1.0f : 0.0f, k->in_gain,
          k->in_off, k->in_inv ? 1.0f : 0.0f);
      gst_gl_shader_set_uniform_4f (sh, "k_own", k->q_gain, k->q_off,
          k->q_mask ? 1.0f : 0.0f, k->in_mask ? 1.0f : 0.0f);
      gst_gl_shader_set_uniform_2f (sh, "k_out", k->out_gain, k->out_off);
    }
    gl->ActiveTexture (GL_TEXTURE3);
    gl->BindTexture (GL_TEXTURE_2D, gst_gl_memory_get_texture_id (src[1]));
    if (target != out && !gst_memory_map ((GstMemory *) target, &map,
            GST_MAP_WRITE | GST_MAP_GL)) {
      ok = FALSE;
      break;
    }
    gst_gl_filter_render_to_target_with_shader (filter, src[0], target, sh);
    if (target != out)
      gst_memory_unmap ((GstMemory *) target, &map);
    for (gint s = 0; s < 2; s++) {
      const gint from = s ? p->in2 : p->in;
      if (from >= 0 && last[from] == i)
        gst_clear_buffer (&bufs[from]);
    }
  }
  for (gint i = 0; i < np; i++)
    gst_clear_buffer (&bufs[i]);
  return ok;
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
  gboolean probe;               /* a node input probe (+ its key), else thumbs */
  gint n, cols, cw, ch, aw, ah;
  gint *slots;
  gchar *ids;
  GstBuffer *atlas;
  GstGLMemory *mem;
} Thumbs;

/* Takes an aw x ah RGBA buffer from *pool (re-made on a size change). */
static gboolean
gst_gl_grade_graph_atlas_acquire (GstGLGradeGraph * self,
    GstGLContext * context, Thumbs * t, GstBufferPool ** pool, gint * pw,
    gint * ph)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  if (!*pool || *pw != t->aw || *ph != t->ah) {
    GstCaps *caps = gst_caps_copy (filter->out_caps);
    GstVideoInfo vi;
    GstStructure *config;
    if (*pool) {
      gst_buffer_pool_set_active (*pool, FALSE);
      gst_object_unref (*pool);
      *pool = NULL;
    }
    gst_caps_set_simple (caps, "format", G_TYPE_STRING, "RGBA", "width",
        G_TYPE_INT, t->aw, "height", G_TYPE_INT, t->ah, NULL);
    gst_video_info_from_caps (&vi, caps);
    *pool = gst_gl_buffer_pool_new (context);
    config = gst_buffer_pool_get_config (*pool);
    gst_buffer_pool_config_set_params (config, caps, GST_VIDEO_INFO_SIZE (&vi),
        0, 0);
    gst_caps_unref (caps);
    if (!gst_buffer_pool_set_config (*pool, config)
        || !gst_buffer_pool_set_active (*pool, TRUE)) {
      gst_object_unref (*pool);
      *pool = NULL;
    }
    *pw = t->aw;
    *ph = t->ah;
  }
  if (!*pool || gst_buffer_pool_acquire_buffer (*pool, &t->atlas,
          NULL) != GST_FLOW_OK) {
    g_free (t->slots);
    g_free (t->ids);
    t->slots = NULL;
    t->ids = NULL;
    return FALSE;
  }
  if (!self->atlas_fbo)
    self->atlas_fbo = gst_gl_framebuffer_new (context);
  t->mem = (GstGLMemory *) gst_buffer_peek_memory (t->atlas, 0);
  t->on = TRUE;
  return TRUE;
}

/* The node input probe of this frame, when one is set and due. */
static gboolean
gst_gl_grade_graph_probe_begin (GstGLGradeGraph * self, GstGLContext * context,
    GgGraph * g, Thumbs * t)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  gchar *node;
  gint width, slot, key;
  guint gen;

  memset (t, 0, sizeof (*t));
  g_mutex_lock (&self->lock);
  node = g_strdup (self->probe_node ? self->probe_node : "");
  width = self->probe_width;
  gen = self->graph_gen * 7919u + self->probe_gen;
  g_mutex_unlock (&self->lock);
  slot = gg_probe_slot (g, node, &key);
  if (slot < 0 || width <= 0
      || !gg_thumbs_due (&self->probe_clock, GST_ELEMENT (self),
              self->is_first, GST_BUFFER_PTS (filter->inbuf),
          gen, width)) {
    g_free (node);
    return FALSE;
  }
  t->probe = TRUE;
  t->n = key >= 0 ? 2 : 1;      /* below it: the node's key */
  t->cols = 1;
  t->slots = g_new (gint, 2);
  t->slots[0] = slot;
  t->slots[1] = key;
  t->ids = node;
  gg_probe_geometry (GST_VIDEO_INFO_WIDTH (&filter->out_info),
      GST_VIDEO_INFO_HEIGHT (&filter->out_info), width, &t->cw, &t->ch);
  t->aw = t->cw;
  t->ah = t->ch * t->n;
  return gst_gl_grade_graph_atlas_acquire (self, context, t, &self->probe_pool,
      &self->probe_w, &self->probe_h);
}

static gboolean
gst_gl_grade_graph_thumbs_begin (GstGLGradeGraph * self, GstGLContext * context,
    GgGraph * g, Thumbs * t)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  gint rows;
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
  if (!gg_thumbs_due (&self->thumb_clock, GST_ELEMENT (self),
              self->is_first, GST_BUFFER_PTS (filter->inbuf), gen,
          width))
    return FALSE;

  t->n = gg_thumb_entries (g, &t->slots, &t->ids);
  gg_thumb_geometry (GST_VIDEO_INFO_WIDTH (&filter->out_info),
      GST_VIDEO_INFO_HEIGHT (&filter->out_info), width, t->n, &t->cw, &t->ch,
      &t->cols, &rows);
  t->aw = t->cw * t->cols;
  t->ah = t->ch * rows;
  return gst_gl_grade_graph_atlas_acquire (self, context, t, &self->atlas_pool,
      &self->atlas_w, &self->atlas_h);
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
    gst_gl_framebuffer_draw_to_texture (self->atlas_fbo, t->mem,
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
  gst_video_info_set_format (&vi, GST_VIDEO_FORMAT_RGBA, t->aw, t->ah);
  if (gst_video_frame_map (&vf, &vi, t->atlas, GST_MAP_READ)) {
    const gsize row = (gsize) t->aw * 4;
    GstBuffer *out = gst_buffer_new_allocate (NULL, row * t->ah, NULL);
    GstMapInfo om;
    gst_buffer_map (out, &om, GST_MAP_WRITE);
    for (gint y = 0; y < t->ah; y++)
      memcpy (om.data + row * y, (guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&vf, 0)
          + (gsize) GST_VIDEO_FRAME_PLANE_STRIDE (&vf, 0) * y, row);
    gst_buffer_unmap (out, &om);
    gst_video_frame_unmap (&vf);
    if (t->probe)
      gg_probe_post (GST_ELEMENT (self), t->ids, t->cw, t->ch, t->n > 1,
          GST_BUFFER_PTS (GST_GL_FILTER (self)->inbuf), out);
    else
      gg_thumb_post (GST_ELEMENT (self), t->ids, t->n, t->cols, t->cw, t->ch,
          GST_BUFFER_PTS (GST_GL_FILTER (self)->inbuf), out);
  }
  gst_buffer_unref (t->atlas);
  g_free (t->slots);
  g_free (t->ids);
  t->on = FALSE;
}

/* A picture for a part cut out, from its own pool. */
static GstBuffer *
gst_gl_grade_graph_cut_buffer (GstGLGradeGraph * self, GstGLContext * context)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  Thumbs t = { 0, };
  GstBuffer *b;

  t.aw = GST_VIDEO_INFO_WIDTH (&filter->out_info);
  t.ah = GST_VIDEO_INFO_HEIGHT (&filter->out_info);
  if (!gst_gl_grade_graph_atlas_acquire (self, context, &t, &self->cut_pool,
          &self->cut_w, &self->cut_h))
    return NULL;
  b = t.atlas;
  if (!gst_buffer_get_gl_sync_meta (b))
    gst_buffer_add_gl_sync_meta (context, b);
  return b;
}

/* The graph's work on one picture. again: the part cut out of the same frame
 * (cpu/gstcut.h) goes through an element after the grade. *cut: what this
 * graph cuts out, transfer full; NULL when it does not. */
static gboolean
gst_gl_grade_graph_run (GstGLGradeGraph * self, GstGLMemory * in,
    GstGLMemory * out, gboolean again, GstBuffer ** cut)
{
  GstGLFilter *filter = GST_GL_FILTER (self);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  const GstGLFuncs *gl = context->gl_vtable;
  GgGraph *g, *base;
  gint64 offset;
  gdouble t;
  GstBuffer **bufs;
  GstGLMemory **mem;
  gboolean ok = TRUE, wrote_out = FALSE;
  Thumbs thumbs, probe;

  if (!self->shader) {
    GError *err = NULL;
    self->shader = gst_gl_grade_graph_build_shader (context, graph_frag_body,
        &self->have_lut_shader, &self->have_matte_shader, &err);
    if (!self->shader) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("failed to compile grade graph shader: %s",
              err ? err->message : "unknown"));
      g_clear_error (&err);
      return FALSE;
    }
  }

  g_mutex_lock (&self->lock);
  base = gg_graph_ref (self->graph);
  offset = self->time_offset;
  g_mutex_unlock (&self->lock);
  t = gg_media_time (&GST_BASE_TRANSFORM (filter)->segment,
      GST_BUFFER_PTS (filter->inbuf), offset);
  g = gg_graph_at (base, t);
  gg_graph_unref (base);
  self->time = t;
  if (!again)
    self->is_first =
        g_atomic_int_compare_and_exchange (&self->first, TRUE, FALSE);
  gg_objects_at (g, &self->obj_cache, t, self->is_first,
      GST_VIDEO_INFO_WIDTH (&filter->out_info),
      GST_VIDEO_INFO_HEIGHT (&filter->out_info));
  gst_gl_grade_graph_upload_objs (self, context, g);

  if (g != self->gl_graph)
    gst_gl_grade_graph_upload (self, context, g);

  const gint fw = GST_VIDEO_INFO_WIDTH (&filter->out_info);
  const gint fh = GST_VIDEO_INFO_HEIGHT (&filter->out_info);
  gint md_w, md_h;
  gboolean pools = g->n_ops == 0
      || gst_gl_grade_graph_ensure_pool (self, context, fw, fh, &self->pool,
      &self->pool_w, &self->pool_h);
  gg_md_grid (fw, fh, &md_w, &md_h);
  for (gint i = 0; i < g->n_ops && pools; i++)
    if (g->ops[i].kind == GG_OP_MD_DOWN) {
      pools = gst_gl_grade_graph_ensure_pool (self, context, md_w, md_h,
          &self->md_pool, &self->md_w, &self->md_h);
      break;
    }
  if (!pools) {
    GST_ELEMENT_ERROR (self, RESOURCE, FAILED, (NULL),
        ("could not create the intermediate texture pool"));
    gg_graph_unref (g);
    return FALSE;
  }

  bufs = g_new0 (GstBuffer *, g->n_slots);
  mem = g_new0 (GstGLMemory *, g->n_slots);
  mem[0] = in;

  /* node thumbnails: each slot is drawn into the atlas while it exists */
  memset (&thumbs, 0, sizeof (thumbs));
  memset (&probe, 0, sizeof (probe));
  if (!again) {
    gst_gl_grade_graph_thumbs_begin (self, context, g, &thumbs);
    gst_gl_grade_graph_thumbs_slot (self, &thumbs, 0, in);
    gst_gl_grade_graph_probe_begin (self, context, g, &probe);
    gst_gl_grade_graph_thumbs_slot (self, &probe, 0, in);
  }

  gst_gl_shader_use (self->shader);
  for (gint i = 0; i < g->n_ops && ok; i++) {
    const GgOp *op = &g->ops[i];
    GstGLMemory *target;
    GstMapInfo map;
    gfloat opv;

    if (op->out == g->final_slot && (i == g->n_ops - 1 || g->cut_slot >= 0)) {
      target = mem[op->out] = out;
      wrote_out = TRUE;
    } else {
      GstBuffer *b = NULL;
      if (op->out == g->cut_slot) {
        b = gst_gl_grade_graph_cut_buffer (self, context);
        if (b)
          *cut = gst_buffer_ref (b);
        else {
          ok = FALSE;
          break;
        }
      } else if (gst_buffer_pool_acquire_buffer (op->kind >= GG_OP_MD_DOWN ?
              self->md_pool : self->pool, &b, NULL) != GST_FLOW_OK || !b) {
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
      case GG_OP_CHANNELS: opv = OPV_CHANNELS; break;
      case GG_OP_COMPOSITE: opv = OPV_COMPOSITE; break;
      case GG_OP_KEYMIX: opv = OPV_KEYMIX; break;
      case GG_OP_MD_DOWN: opv = OPV_MD_DOWN; break;
      case GG_OP_MD_BLUR_H:
      case GG_OP_MD_BLUR_V: opv = OPV_MD_BLUR; break;
      default: opv = OPV_LAYER; break;
    }
    if (op->kind != GG_OP_KEY && op->kind != GG_OP_FX
        && op->kind != GG_OP_MEDIA) {
      gst_gl_shader_use (self->shader);
      gst_gl_grade_graph_set_op_uniforms (self, gl, g, op, opv);
      for (gint k = 1; k < op->n_in; k++) {
        gl->ActiveTexture (GL_TEXTURE3 + (k - 1));
        gl->BindTexture (GL_TEXTURE_2D,
            gst_gl_memory_get_texture_id (mem[op->in[k]]));
      }
      if (op->key >= 0) {
        gl->ActiveTexture (GL_TEXTURE4);        /* in2 */
        gl->BindTexture (GL_TEXTURE_2D,
            gst_gl_memory_get_texture_id (mem[op->key]));
      }
    }

    if (target != out && !gst_memory_map ((GstMemory *) target, &map,
            GST_MAP_WRITE | GST_MAP_GL)) {
      ok = FALSE;
      break;
    }
    if (op->kind == GG_OP_KEY)
      ok = gst_gl_grade_graph_run_key (self, context, &g->nodes[op->node],
          mem[op->in[0]], op->n_in > 1 ? mem[op->in[1]] : NULL, target);
    else if (op->kind == GG_OP_FX || op->kind == GG_OP_MEDIA)
      ok = gst_gl_grade_graph_run_fx (self, context, op->kind == GG_OP_FX ?
          &g->nodes[op->node].fx[(gint) op->w[0]] : NULL,
          &g->nodes[op->node], mem[op->in[0]], target);
    else
      gst_gl_filter_render_to_target_with_shader (filter, mem[op->in[0]],
          target, self->shader);
    if (target != out)
      gst_memory_unmap ((GstMemory *) target, &map);
    gst_gl_grade_graph_thumbs_slot (self, &thumbs, op->out, target);
    gst_gl_grade_graph_thumbs_slot (self, &probe, op->out, target);

    /* release the intermediates this op read for the last time */
    for (gint k = 0; k <= op->n_in; k++) {
      gint s = k < op->n_in ? op->in[k] : op->key;
      if (s > 0 && g->last_use[s] == i && bufs[s]) {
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
  gst_gl_grade_graph_thumbs_end (self, &probe);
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

static gboolean
gst_gl_grade_graph_filter_texture (GstGLFilter * filter, GstGLMemory * in,
    GstGLMemory * out)
{
  GstGLGradeGraph *self = GST_GL_GRADE_GRAPH (filter);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  GstBuffer *had = gcc_buffer_get_cut (filter->inbuf);
  GstBuffer *cut = NULL, *none = NULL;
  gboolean ok = gst_gl_grade_graph_run (self, in, out, FALSE, &cut);

  if (ok && had && !cut) {
    GstMapInfo from, to;
    GstMemory *hm = gst_buffer_peek_memory (had, 0), *cm;
    GstGLSyncMeta *sync = gst_buffer_get_gl_sync_meta (had);
    cut = gst_gl_grade_graph_cut_buffer (self, context);
    cm = cut ? gst_buffer_peek_memory (cut, 0) : NULL;
    if (sync)
      gst_gl_sync_meta_wait (sync, context);
    ok = cm && gst_memory_map (hm, &from, GST_MAP_READ | GST_MAP_GL);
    if (ok && (ok = gst_memory_map (cm, &to, GST_MAP_WRITE | GST_MAP_GL))) {
      ok = gst_gl_grade_graph_run (self, (GstGLMemory *) hm,
          (GstGLMemory *) cm, TRUE, &none);
      gst_memory_unmap (cm, &to);
    }
    if (cm)
      gst_memory_unmap (hm, &from);
  }
  if (cut) {
    GstGLSyncMeta *sync = gst_buffer_get_gl_sync_meta (cut);
    if (sync)
      gst_gl_sync_meta_set_sync_point (sync, context);
  }
  self->cut = cut;
  return ok;
}

static GstFlowReturn
gst_gl_grade_graph_transform (GstBaseTransform * trans, GstBuffer * inbuf,
    GstBuffer * outbuf)
{
  GstGLGradeGraph *self = GST_GL_GRADE_GRAPH (trans);
  GstFlowReturn r =
      GST_BASE_TRANSFORM_CLASS (gst_gl_grade_graph_parent_class)->transform
      (trans, inbuf, outbuf);
  /* (the frame's buffer could not be written to while it was mapped) */
  gcc_buffer_set_cut (outbuf, self->cut);
  self->cut = NULL;
  return r;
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
  if (self->md_pool) {
    gst_buffer_pool_set_active (self->md_pool, FALSE);
    gst_object_unref (self->md_pool);
    self->md_pool = NULL;
  }
  if (self->atlas_pool) {
    gst_buffer_pool_set_active (self->atlas_pool, FALSE);
    gst_object_unref (self->atlas_pool);
    self->atlas_pool = NULL;
  }
  if (self->cut_pool) {
    gst_buffer_pool_set_active (self->cut_pool, FALSE);
    gst_object_unref (self->cut_pool);
    self->cut_pool = NULL;
  }
  if (self->probe_pool) {
    gst_buffer_pool_set_active (self->probe_pool, FALSE);
    gst_object_unref (self->probe_pool);
    self->probe_pool = NULL;
  }
  gst_clear_object (&self->atlas_fbo);
  memset (&self->thumb_clock, 0, sizeof (self->thumb_clock));
  memset (&self->probe_clock, 0, sizeof (self->probe_clock));
  if (self->curve_tex && gl) {
    gl->DeleteTextures (1, &self->curve_tex);
  }
  self->curve_tex = 0;
  if (self->matte_tex && gl)
    gl->DeleteTextures (1, &self->matte_tex);
  self->matte_tex = 0;
  self->matte_rows = 0;
  gst_gl_grade_graph_free_luts (self, gl, NULL);
  gst_gl_grade_graph_free_pics (self, gl, NULL);
  gst_gl_grade_graph_free_objs (self, gl);
  if (self->gl_graph) {
    gg_graph_unref (self->gl_graph);
    self->gl_graph = NULL;      /* re-upload on a new context */
  }
  if (self->shader) {
    gst_object_unref (self->shader);
    self->shader = NULL;
  }
  gst_clear_object (&self->key_shader);
  gst_clear_object (&self->fx_shader);
  for (gint i = 0; i < FX_POOLS; i++)
    if (self->fx_pools[i].pool) {
      gst_buffer_pool_set_active (self->fx_pools[i].pool, FALSE);
      gst_clear_object (&self->fx_pools[i].pool);
    }
  if (self->noise_tex && gl)
    gl->DeleteTextures (1, &self->noise_tex);
  self->noise_tex = 0;

  GST_GL_BASE_FILTER_CLASS (gst_gl_grade_graph_parent_class)->gl_stop (base);
}

/* ---------------------------------------------------------------- GObject */

static void
gst_gl_grade_graph_set_graph (GstGLGradeGraph * self, const gchar * str,
    const gchar * node)
{
  GgGraph *g, *old;
  gchar *warn = NULL;
  gchar *s, *probe;

  /* node: a new probe node with the present graph; else a new graph */
  g_mutex_lock (&self->lock);
  if (node ? g_strcmp0 (node, self->probe_node) == 0
      : g_strcmp0 (str, self->graph_str) == 0) {
    g_mutex_unlock (&self->lock);
    return;
  }
  if (node) {
    g_free (self->probe_node);
    self->probe_node = g_strdup (node);
    self->probe_gen++;
  }
  s = g_strdup (node ? self->graph_str : str);
  probe = g_strdup (self->probe_node);
  g_mutex_unlock (&self->lock);

  g = gg_graph_new (s, probe);  /* parse (and LUT loading) outside the lock */
  if (!g->valid)
    warn = g_strdup_printf ("invalid grade graph (%s): the grade passes the "
        "picture through", g->error);
  else if (g->warnings->len)
    warn = g_strdup ((const gchar *) g_ptr_array_index (g->warnings, 0));

  g_mutex_lock (&self->lock);
  g_free (self->graph_str);
  self->graph_str = s;
  old = self->graph;
  self->graph = g;
  if (!node)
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
  g_free (probe);
  gg_graph_unref (old);
}

static void
gst_gl_grade_graph_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstGLGradeGraph *self = GST_GL_GRADE_GRAPH (object);

  switch (prop_id) {
    case PROP_GRAPH:
      gst_gl_grade_graph_set_graph (self, g_value_get_string (value), NULL);
      break;
    case PROP_NODE_THUMBS:
      g_mutex_lock (&self->lock);
      self->node_thumbs = g_value_get_boolean (value);
      self->graph_gen++;        /* first frame after switching on: now */
      g_mutex_unlock (&self->lock);
      break;
    case PROP_PROBE_NODE:
      gst_gl_grade_graph_set_graph (self, NULL, g_value_get_string (value) ?
          g_value_get_string (value) : "");
      break;
    case PROP_PROBE_WIDTH:
      g_mutex_lock (&self->lock);
      self->probe_width = g_value_get_int (value);
      self->probe_gen++;
      g_mutex_unlock (&self->lock);
      break;
    case PROP_BYPASS_EMPTY:
      g_mutex_lock (&self->lock);
      self->bypass_empty = g_value_get_boolean (value);
      g_mutex_unlock (&self->lock);
      break;
    case PROP_TIME_OFFSET:
      g_mutex_lock (&self->lock);
      self->time_offset = g_value_get_int64 (value);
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
    case PROP_BYPASS_EMPTY:
      g_value_set_boolean (value, self->bypass_empty);
      break;
    case PROP_TIME_OFFSET:
      g_mutex_lock (&self->lock);
      g_value_set_int64 (value, self->time_offset);
      g_mutex_unlock (&self->lock);
      break;
    case PROP_NODE_THUMB_WIDTH:
      g_value_set_int (value, self->node_thumb_width);
      break;
    case PROP_PROBE_NODE:
      g_mutex_lock (&self->lock);
      g_value_set_string (value, self->probe_node);
      g_mutex_unlock (&self->lock);
      break;
    case PROP_PROBE_WIDTH:
      g_value_set_int (value, self->probe_width);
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
  gst_gl_grade_graph_free_pics (self, NULL, NULL);
  g_array_unref (self->pics);
  g_array_unref (self->luts);
  gst_gl_grade_graph_free_objs (self, NULL);
  g_array_unref (self->objs);
  gg_graph_unref (self->gl_graph);
  gg_graph_unref (self->graph);
  g_free (self->graph_str);
  g_free (self->last_warning);
  g_free (self->probe_node);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_gl_grade_graph_parent_class)->finalize (object);
}

/* Runs in the streaming thread before a buffer is taken: the only moment the
 * mode can change (gstbasetransform.c reads it several times per buffer). The
 * reconfigure makes it decide the output buffers anew. */
static void
gst_gl_grade_graph_before_transform (GstBaseTransform * trans, GstBuffer * buf)
{
  GstGLGradeGraph *self = GST_GL_GRADE_GRAPH (trans);
  gboolean pass;

  g_mutex_lock (&self->lock);
  pass = self->bypass_empty && (!self->graph->valid || self->graph->n_nodes == 0);
  g_mutex_unlock (&self->lock);
  if (pass != gst_base_transform_is_passthrough (trans)) {
    gst_base_transform_set_passthrough (trans, pass);
    gst_base_transform_reconfigure_src (trans);
  }
}

/* A seek or another clip: the next picture is the first one (gg_objects_at ()) */
static gboolean
gst_gl_grade_graph_sink_event (GstBaseTransform * trans, GstEvent * event)
{
  if (GST_EVENT_TYPE (event) == GST_EVENT_SEGMENT
      || GST_EVENT_TYPE (event) == GST_EVENT_FLUSH_STOP)
    g_atomic_int_set (&GST_GL_GRADE_GRAPH (trans)->first, TRUE);
  return GST_BASE_TRANSFORM_CLASS (gst_gl_grade_graph_parent_class)->sink_event
      (trans, event);
}

static void
gst_gl_grade_graph_class_init (GstGLGradeGraphClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  gobject_class->set_property = gst_gl_grade_graph_set_property;
  gobject_class->get_property = gst_gl_grade_graph_get_property;
  gobject_class->finalize = gst_gl_grade_graph_finalize;
  GST_BASE_TRANSFORM_CLASS (klass)->sink_event = gst_gl_grade_graph_sink_event;

  g_object_class_install_property (gobject_class, PROP_GRAPH,
      g_param_spec_string ("graph", "Graph",
          "The grade's node graph as JSON: {\"nodes\":[...],\"links\":[...]} "
          "(see gstgradegraphcommon.h). Empty = passthrough.", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_BYPASS_EMPTY,
      g_param_spec_boolean ("bypass-empty", "Bypass when empty",
          "Hand the buffers through untouched while the graph has no nodes "
          "(the grade of the whole timeline: always in the pipeline, seldom "
          "used)", FALSE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_TIME_OFFSET,
      g_param_spec_int64 ("time-offset", "Time offset",
          "Added to a frame's stream time (ns) to get the media time the "
          "graph's keyframes are in: the clip's in-point", G_MININT64,
          G_MAXINT64, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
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
  g_object_class_install_property (gobject_class, PROP_PROBE_NODE,
      g_param_spec_string ("probe-node", "Probe node",
          "Post this node's INPUT picture as \"gcs-node-probe\" messages "
          "(Colour tab qualifier picker / Highlight); \"\" = off", "",
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_PROBE_WIDTH,
      g_param_spec_int ("probe-width", "Probe width",
          "Width of the probe picture (at most the frame width)", 8,
          GG_PROBE_MAX_WIDTH, 960, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  gst_element_class_set_static_metadata (element_class,
      "Colour grade node graph (GPU)", "Filter/Effect/Video",
      "A colour grade: corrector and 3D LUT nodes connected by serial, "
      "parallel and layer mixer links, on the GPU", "GPU Cine Studio");

  GST_BASE_TRANSFORM_CLASS (klass)->transform =
      GST_DEBUG_FUNCPTR (gst_gl_grade_graph_transform);
  GST_BASE_TRANSFORM_CLASS (klass)->before_transform =
      GST_DEBUG_FUNCPTR (gst_gl_grade_graph_before_transform);
  GST_GL_BASE_FILTER_CLASS (klass)->gl_stop = gst_gl_grade_graph_gl_stop;
  GST_GL_FILTER_CLASS (klass)->filter_texture =
      gst_gl_grade_graph_filter_texture;

  gst_gl_filter_add_rgba_pad_templates (GST_GL_FILTER_CLASS (klass));
}

static void
gst_gl_grade_graph_init (GstGLGradeGraph * self)
{
  g_mutex_init (&self->lock);
  self->graph = gg_graph_new (NULL, NULL);
  self->luts = g_array_new (FALSE, TRUE, sizeof (GlLut));
  self->pics = g_array_new (FALSE, FALSE, sizeof (GlPic));
  self->objs = g_array_new (FALSE, TRUE, sizeof (GlObj));
  self->node_thumb_width = 128;
  self->probe_node = g_strdup ("");
  self->probe_width = 960;
}

gboolean
gst_gl_grade_graph_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_gl_grade_graph_debug, "gccgradegraph", 0,
      "GPU colour grade node graph");
  return gst_element_register (NULL, "gccgradegraph", GST_RANK_NONE,
      GST_TYPE_GL_GRADE_GRAPH);
}
