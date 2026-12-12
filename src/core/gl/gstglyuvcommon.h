/* GPU Cine Studio - shared plumbing for "gccbalance" and "gccgamma".
 *
 * GStreamer's videobalance and gamma work on the NEGOTIATED format. In CPU
 * mode that is the decoder's YUV (NV12/I420): the maths runs on the raw 8-bit
 * Y/Cb/Cr codes of the source, in the source's own matrix and range. Only an
 * RGB input goes through a fixed integer BT.601 limited ("Cog sdtv") matrix
 * with truncating >>8 (gstvideobalance.c / gstgamma.c packed_rgb).
 *
 * The GL elements see RGBA (glcolorconvert already applied the clip's matrix),
 * so to reproduce the CPU element they convert back to the codes with the
 * SAME matrix and range, round to whole codes (recovering what the decoder
 * delivered), apply the CPU formula, and convert forward again. The matrix is
 * taken from the non-user property "source-colorimetry": a GstVideoColorimetry
 * string ("bt709", "bt601", "1:4:7:1", ...) or the special value "rgb" for
 * the fixed integer BT.601 emulation. Everything here is plain GLSL 1.20/1.50
 * with float uniforms only (vendor neutral).
 */
#ifndef __GST_GL_YUV_COMMON_H__
#define __GST_GL_YUV_COMMON_H__

#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/gl/gl.h>
#include <gst/gl/gstglfuncs.h>
#include <gst/gl/gstglshaderstrings.h>
#include <string.h>

typedef struct
{
  gboolean rgb;                 /* fixed integer BT.601 emulation */
  gfloat fwd[9];                /* rows: rgb(0..255) -> code - off */
  gfloat off[3];                /* code offsets (16,128,128 / 0,128,128) */
  gfloat inv[9];                /* rows: (code - off) -> rgb(0..255) */
} GccYuvMatrix;

#define GCC_DEFAULT_COLORIMETRY "bt709"

/* 3x3 inverse (row-major); returns FALSE if singular. */
static gboolean
gcc_yuv_invert3 (const gdouble * m, gdouble * out)
{
  gdouble c00 = m[4] * m[8] - m[5] * m[7];
  gdouble c01 = m[5] * m[6] - m[3] * m[8];
  gdouble c02 = m[3] * m[7] - m[4] * m[6];
  gdouble det = m[0] * c00 + m[1] * c01 + m[2] * c02;
  if (det == 0.0)
    return FALSE;
  out[0] = c00 / det;
  out[1] = (m[2] * m[7] - m[1] * m[8]) / det;
  out[2] = (m[1] * m[5] - m[2] * m[4]) / det;
  out[3] = c01 / det;
  out[4] = (m[0] * m[8] - m[2] * m[6]) / det;
  out[5] = (m[2] * m[3] - m[0] * m[5]) / det;
  out[6] = c02 / det;
  out[7] = (m[1] * m[6] - m[0] * m[7]) / det;
  out[8] = (m[0] * m[4] - m[1] * m[3]) / det;
  return TRUE;
}

/* Builds the matrices for a colorimetry string. Unparseable or non-YUV
 * strings fall back to BT.709 limited. Returns FALSE (and fills the default)
 * when the string could not be used. */
static gboolean
gcc_yuv_matrix_from_string (const gchar * str, GccYuvMatrix * out)
{
  GstVideoColorimetry ci;
  gdouble kr = 0, kb = 0;
  gboolean ok = TRUE;

  memset (out, 0, sizeof (*out));
  if (str && g_ascii_strcasecmp (str, "rgb") == 0) {
    out->rgb = TRUE;
    return TRUE;
  }
  if (!str || !gst_video_colorimetry_from_string (&ci, str) ||
      !gst_video_color_matrix_get_Kr_Kb (ci.matrix, &kr, &kb)) {
    ok = FALSE;
    gst_video_colorimetry_from_string (&ci, GCC_DEFAULT_COLORIMETRY);
    gst_video_color_matrix_get_Kr_Kb (ci.matrix, &kr, &kb);
  }

  gint offset[GST_VIDEO_MAX_COMPONENTS], scale[GST_VIDEO_MAX_COMPONENTS];
  const GstVideoFormatInfo *finfo =
      gst_video_format_get_info (GST_VIDEO_FORMAT_NV12);
  gst_video_color_range_offsets (ci.range, finfo, offset, scale);

  gdouble kg = 1.0 - kr - kb;
  gdouble ys = scale[0] / 255.0, cs = scale[1] / 255.0;
  /* Y' = Kr R + Kg G + Kb B ; Cb = (B - Y')/(2(1-Kb)) ; Cr = (R - Y')/(2(1-Kr)) */
  gdouble f[9] = {
    ys * kr, ys * kg, ys * kb,
    cs * (-kr) / (2 * (1 - kb)), cs * (-kg) / (2 * (1 - kb)),
    cs * (1 - kb) / (2 * (1 - kb)),
    cs * (1 - kr) / (2 * (1 - kr)), cs * (-kg) / (2 * (1 - kr)),
    cs * (-kb) / (2 * (1 - kr)),
  };
  gdouble inv[9];
  if (!gcc_yuv_invert3 (f, inv)) {
    ok = FALSE;
    memset (inv, 0, sizeof (inv));
  }
  for (int i = 0; i < 9; i++) {
    out->fwd[i] = (gfloat) f[i];
    out->inv[i] = (gfloat) inv[i];
  }
  out->off[0] = (gfloat) offset[0];
  out->off[1] = (gfloat) offset[1];
  out->off[2] = (gfloat) offset[2];
  return ok;
}

/* --------------------------------------------------------------- GLSL */

static const gchar *gcc_yuv_vert_modern =
    "in vec4 a_position;\n"
    "in vec2 a_texcoord;\n"
    "out vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";
static const gchar *gcc_yuv_vert_legacy =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texcoord;\n"
    "varying vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";

static const gchar *gcc_yuv_frag_prologue_modern =
    "in vec2 v_texcoord;\n"
    "out vec4 fragColor;\n"
    "#define TEX2D texture\n";
static const gchar *gcc_yuv_frag_prologue_legacy =
    "varying vec2 v_texcoord;\n"
    "#define fragColor gl_FragColor\n"
    "#define TEX2D texture2D\n";

/* The effect's own transfer functions are NOT evaluated in float32 in the
 * shader: they are built on the CPU with the CPU elements' exact double
 * arithmetic (rint / pow / floor) into a small RGBA8 table
 * (linear filter: exact at integer codes; bound on texture unit 2, because
 * GstGLFilter itself uses unit 1 for the input) and only looked up here. That
 * reproduces the CPU tables bit for bit regardless of how a driver contracts float expressions
 * (fma) or rounds pow() near .5 ties. */

/* Shared by both effects: uniforms + code<->rgb helpers. The effect's own
 * body supplies "vec3 gcc_effect (vec3 yuv)" operating on (Y, Cb+128, Cr+128)
 * codes 0..255 and is concatenated after this.
 *
 * YUV sources: Y is recovered as a whole code (the decoder delivered integer
 * Y and the recovery noise from 8-bit RGB is < 0.5); chroma is kept as the
 * recovered real number (for 4:2:0 the chroma at a pixel is an interpolation
 * between integer codes, rounding it would only add noise). The effect's
 * CHANGE of the codes is added to the source RGB through the inverse matrix,
 * so the source's own 8-bit quantization is kept and channels the effect does
 * not touch (chroma under brightness, luma under gamma) stay exactly as they
 * were. Measured on real 4:2:0 footage against the CPU element this is much
 * closer than re-deriving the RGB from rounded codes (hue/saturation: 5-50x
 * fewer pixels off by more than 2 levels); the price is ~1 level of
 * double-rounding noise on 4:4:4 data. RGB sources ("rgb") instead reproduce
 * the CPU element's integer maths bit for bit. */
static const gchar *gcc_yuv_frag_common =
    "uniform sampler2D tex;\n"
    "uniform sampler2D lut;\n"       /* RGBA8 code tables, see below */
    "uniform float neutral;\n"        /* 1 = effect is a no-op: pass src */
    "uniform float rgbmode;\n"       /* 1 = fixed integer BT.601 */
    "uniform vec3 f0;\n" "uniform vec3 f1;\n" "uniform vec3 f2;\n"
    "uniform vec3 foff;\n"
    "uniform vec3 i0;\n" "uniform vec3 i1;\n" "uniform vec3 i2;\n"
    "vec3 gcc_effect (vec3 yuv);\n"
    "void main (void)\n"
    "{\n"
    "  vec4 src = TEX2D (tex, v_texcoord);\n"
    "  if (neutral > 0.5) {\n"
    "    fragColor = src;\n"
    "    return;\n"
    "  }\n"
    "  vec3 rgb = floor (clamp (src.rgb, 0.0, 1.0) * 255.0 + 0.5);\n"
    "  vec3 res;\n"
    "  if (rgbmode > 0.5) {\n"
    "    float y = floor ((66.0 * rgb.r + 129.0 * rgb.g + 25.0 * rgb.b + 4096.0) / 256.0);\n"
    "    float u = floor ((-38.0 * rgb.r - 74.0 * rgb.g + 112.0 * rgb.b + 32768.0) / 256.0);\n"
    "    float v = floor ((112.0 * rgb.r - 94.0 * rgb.g - 18.0 * rgb.b + 32768.0) / 256.0);\n"
    "    vec3 o = gcc_effect (clamp (vec3 (y, u, v), 0.0, 255.0));\n"
    "    res = floor (vec3 (\n"
    "        (298.0 * o.x + 409.0 * o.z - 57068.0) / 256.0,\n"
    "        (298.0 * o.x - 100.0 * o.y - 208.0 * o.z + 34707.0) / 256.0,\n"
    "        (298.0 * o.x + 516.0 * o.y - 70870.0) / 256.0));\n"
    "  } else {\n"
    "    vec3 raw = vec3 (dot (f0, rgb), dot (f1, rgb), dot (f2, rgb)) + foff;\n"
    "    vec3 yuv = clamp (vec3 (floor (raw.x + 0.5), raw.yz), 0.0, 255.0);\n"
    "    vec3 d = gcc_effect (yuv) - yuv;\n"
    "    res = rgb + vec3 (dot (i0, d), dot (i1, d), dot (i2, d));\n"
    "  }\n"
    "  fragColor = vec4 (clamp (res, 0.0, 255.0) / 255.0, src.a);\n"
    "}\n";

/* Builds the program from the effect-specific GLSL function(s). */
static GstGLShader *
gcc_yuv_build_shader (GstGLContext * context, const gchar * effect_src,
    GError ** error)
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
    vert_src = gcc_yuv_vert_modern;
    frag_prologue = gcc_yuv_frag_prologue_modern;
  } else {
    version = GST_GLSL_VERSION_120;
    profile = GST_GLSL_PROFILE_COMPATIBILITY;
    version_line = "#version 120\n";
    vert_src = gcc_yuv_vert_legacy;
    frag_prologue = gcc_yuv_frag_prologue_legacy;
  }

  vert = g_strconcat (version_line, vert_src, NULL);
  frag = g_strconcat (version_line, frag_prologue, gcc_yuv_frag_common,
      effect_src, NULL);

  vert_stage = gst_glsl_stage_new_with_string (context, GL_VERTEX_SHADER,
      version, profile, vert);
  frag_stage = gst_glsl_stage_new_with_string (context, GL_FRAGMENT_SHADER,
      version, profile, frag);
  g_free (vert);
  g_free (frag);

  return gst_gl_shader_new_link_with_stages (context, error,
      vert_stage, frag_stage, NULL);
}

/* (Re)creates texture *tex (RGBA8, w x h, linear, clamped) on unit 2. */
static void
gcc_lut_upload (GstGLContext * context, guint * tex, gint w, gint h,
    const guint8 * rgba)
{
  const GstGLFuncs *gl = context->gl_vtable;

  if (!*tex)
    gl->GenTextures (1, tex);
  gl->ActiveTexture (GL_TEXTURE2);
  gl->BindTexture (GL_TEXTURE_2D, *tex);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  gl->PixelStorei (GL_UNPACK_ALIGNMENT, 4);
  gl->TexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA,
      GL_UNSIGNED_BYTE, rgba);
  gl->ActiveTexture (GL_TEXTURE0);
}

/* Binds the table on unit 2 for the draw (shader must be in use). */
static void
gcc_lut_bind (GstGLContext * context, GstGLShader * s, guint tex)
{
  const GstGLFuncs *gl = context->gl_vtable;

  gl->ActiveTexture (GL_TEXTURE2);
  gl->BindTexture (GL_TEXTURE_2D, tex);
  gst_gl_shader_set_uniform_1i (s, "lut", 2);
  gl->ActiveTexture (GL_TEXTURE0);
}

/* Sets the matrix/mode uniforms (shader must be in use). */
static void
gcc_yuv_set_matrix_uniforms (GstGLShader * s, const GccYuvMatrix * m,
    gboolean neutral)
{
  gst_gl_shader_set_uniform_1f (s, "neutral", neutral ? 1.0f : 0.0f);
  gst_gl_shader_set_uniform_1f (s, "rgbmode", m->rgb ? 1.0f : 0.0f);
  gst_gl_shader_set_uniform_3fv (s, "f0", 1, (gfloat *) & m->fwd[0]);
  gst_gl_shader_set_uniform_3fv (s, "f1", 1, (gfloat *) & m->fwd[3]);
  gst_gl_shader_set_uniform_3fv (s, "f2", 1, (gfloat *) & m->fwd[6]);
  gst_gl_shader_set_uniform_3fv (s, "foff", 1, (gfloat *) m->off);
  gst_gl_shader_set_uniform_3fv (s, "i0", 1, (gfloat *) & m->inv[0]);
  gst_gl_shader_set_uniform_3fv (s, "i1", 1, (gfloat *) & m->inv[3]);
  gst_gl_shader_set_uniform_3fv (s, "i2", 1, (gfloat *) & m->inv[6]);
}

#endif
