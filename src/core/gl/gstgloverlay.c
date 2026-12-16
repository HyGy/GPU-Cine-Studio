/* GPU Cine Studio - "gccoverlay": GPU port of gdkpixbufoverlay.
 *
 * Same property names/ranges/defaults as the CPU element (location, alpha,
 * offset-x/y, relative-x/y, coef-x/y, overlay-width/height, positioning-mode;
 * the "pixbuf" object property is not offered). The image is decoded with
 * gdk_pixbuf_new_from_file() exactly like the CPU element (no EXIF
 * orientation applied), on the thread that sets "location", and uploaded to a
 * GL texture once, on the GL thread, when it changed (dirty flag - same
 * pattern as gcclut3d).
 *
 * The fragment shader replicates what the CPU element does to an RGBA frame
 * (gst_video_overlay_composition_blend -> gst_video_blend), in 8-bit integer
 * arithmetic carried in floats (all intermediate values are < 2^24, so they
 * are exact):
 *   - the rectangle position is computed on the CPU with the CPU element's
 *     own expressions (int truncation included); the part outside the video is
 *     clipped;
 *   - overlay-width/height != image size scales with the same fixed-point
 *     bilinear as gst_video_blend_scale_linear_RGBA (corner-aligned, 8 bit
 *     fraction, horizontal pass then vertical pass);
 *   - asrc = a * int(255 * alpha) / 255;  out = (cA*asrc + cB*aB*(255-asrc)/255)
 *     / (asrc + aB*(255-asrc)/255)  (non-premultiplied OVER, truncating).
 * The CPU element blends AFTER chroma subsampling when the video is YUV
 * (export in CPU mode); GL mode only ever sees RGBA, which is what we match.
 * Never calls set_passthrough: without an image the shader copies the frame.
 */

#include <math.h>
#include "gstgloverlay.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gst/gl/gstglfuncs.h>
#include <gst/gl/gstglshaderstrings.h>
#include <string.h>

GST_DEBUG_CATEGORY_STATIC (gst_gl_gcc_overlay_debug);
#define GST_CAT_DEFAULT gst_gl_gcc_overlay_debug

typedef enum
{
  GCC_OVERLAY_POS_RELATIVE_TO_EDGES = 0,
  GCC_OVERLAY_POS_ABSOLUTE = 1
} GccOverlayPositioningMode;

static GType
gcc_overlay_positioning_mode_get_type (void)
{
  static const GEnumValue vals[] = {
    {GCC_OVERLAY_POS_RELATIVE_TO_EDGES, "pixels-relative-to-edges",
        "pixels-relative-to-edges"},
    {GCC_OVERLAY_POS_ABSOLUTE, "pixels-absolute", "pixels-absolute"},
    {0, NULL, NULL},
  };
  static GType type;
  if (g_once_init_enter (&type)) {
    GType t = g_enum_register_static ("GccOverlayPositioningMode", vals);
    g_once_init_leave (&type, t);
  }
  return type;
}

#define GCC_TYPE_OVERLAY_POSITIONING_MODE (gcc_overlay_positioning_mode_get_type())

enum
{
  PROP_0,
  PROP_LOCATION,
  PROP_POSITIONING_MODE,
  PROP_OFFSET_X,
  PROP_OFFSET_Y,
  PROP_RELATIVE_X,
  PROP_RELATIVE_Y,
  PROP_COEF_X,
  PROP_COEF_Y,
  PROP_OVERLAY_WIDTH,
  PROP_OVERLAY_HEIGHT,
  PROP_ALPHA,
  PROP_PREVIEW_DIVISOR,
};

struct _GstGLGccOverlay
{
  GstGLFilter parent;

  /* properties + decoded image: written on the app/streaming thread, read on
   * the GL thread */
  GMutex lock;
  gchar *location;
  gint positioning_mode;
  gint offset_x, offset_y;
  gdouble relative_x, relative_y, coef_x, coef_y;
  gint overlay_width, overlay_height;
  gint preview_divisor;
  gdouble alpha;
  guint8 *pixels;               /* decoded RGBA, tightly packed, or NULL */
  gint img_w, img_h;
  gboolean img_dirty;           /* needs (re)upload on the GL thread */
  gboolean reload;              /* GL context was recreated: decode location again */

  /* GL-thread-only */
  GstGLShader *shader;
  guint img_tex;                /* 0 = none */
  gint tex_w, tex_h;
};

G_DEFINE_TYPE (GstGLGccOverlay, gst_gl_gcc_overlay, GST_TYPE_GL_FILTER)

/* ------------------------------------------------------------------ */
/* shader                                                              */
/* ------------------------------------------------------------------ */

static const gchar *ov_frag_body =
    "uniform sampler2D tex;\n"
    "uniform sampler2D img;\n"
    "uniform vec2 vsize;\n"        /* video size in pixels */
    "uniform vec4 rect;\n"         /* x, y, w, h of the overlay on the video */
    "uniform vec2 isize;\n"        /* image size in pixels */
    "uniform vec4 xinc;\n"         /* scaled, q, r, galpha: x_inc = q*256+r */
    "uniform vec2 yinc;\n"         /* y_inc = q*256+r */
    "uniform float enabled;\n"
    /* integer division of exact non-negative floats, robust against an
     * inexact GPU divide */
    "float idiv (float x, float d)\n"
    "{\n"
    "  float q = floor (x / d);\n"
    "  float r = x - q * d;\n"
    "  if (r >= d) q += 1.0;\n"
    "  if (r < 0.0) q -= 1.0;\n"
    "  return q;\n"
    "}\n"
    "vec4 texel (float ix, float iy)\n"
    "{\n"
    "  return floor (TEX2D (img, vec2 ((ix + 0.5) / isize.x,\n"
    "      (iy + 0.5) / isize.y)) * 255.0 + 0.5);\n"
    "}\n"
    "vec4 lerph (vec4 a, vec4 b, float f)\n"
    "{\n"
    "  return a + floor (((b - a) * f) / 256.0);\n"
    "}\n"
    "vec4 lerp8 (vec4 a, vec4 b, float f)\n"
    "{\n"
    "  return a + floor ((((b - a) * f) + 128.0) / 256.0);\n"
    "}\n"
    /* horizontal pass of gst_video_blend_scale_linear_RGBA for source row sy */
    "vec4 hrow (float sy, float qx)\n"
    "{\n"
    "  float p8 = qx * xinc.y + floor (qx * xinc.z / 256.0);\n"
    "  float ix = floor (p8 / 256.0);\n"
    "  float fx = p8 - ix * 256.0;\n"
    "  return lerph (texel (ix, sy), texel (min (ix + 1.0, isize.x - 1.0), sy),\n"
    "      fx);\n"
    "}\n"
    "void main (void)\n"
    "{\n"
    "  vec4 src = TEX2D (tex, v_texcoord);\n"
    "  vec2 q = floor (v_texcoord * vsize) - rect.xy;\n"
    "  if (enabled < 0.5 || q.x < 0.0 || q.y < 0.0 || q.x >= rect.z ||\n"
    "      q.y >= rect.w) {\n"
    "    fragColor = src;\n"
    "    return;\n"
    "  }\n"
    "  vec4 o;\n"
    "  if (xinc.x < 0.5) {\n"
    "    o = texel (q.x, q.y);\n"
    "  } else {\n"
    "    float p8 = q.y * yinc.x + floor (q.y * yinc.y / 256.0);\n"
    "    float iy = floor (p8 / 256.0);\n"
    "    float fy = p8 - iy * 256.0;\n"
    "    vec4 r0 = hrow (iy, q.x);\n"
    "    if (fy < 0.5)\n"
    "      o = r0;\n"
    "    else\n"
    "      o = lerp8 (r0, hrow (min (iy + 1.0, isize.y - 1.0), q.x), fy);\n"
    "  }\n"
    "  vec4 s = floor (src * 255.0 + 0.5);\n"
    "  float asrc = idiv (o.a * xinc.w, 255.0);\n"
    "  if (asrc < 0.5) {\n"
    "    fragColor = src;\n"
    "    return;\n"
    "  }\n"
    "  float fa = asrc + idiv (s.a * (255.0 - asrc), 255.0);\n"
    "  float fd = max (fa, 1.0);\n"
    "  vec3 c;\n"
    "  for (int k = 0; k < 3; k++) {\n"
    "    float cb = k == 0 ? s.r : (k == 1 ? s.g : s.b);\n"
    "    float ca = k == 0 ? o.r : (k == 1 ? o.g : o.b);\n"
    "    float num = ca * asrc + idiv (cb * s.a * (255.0 - asrc), 255.0);\n"
    "    float v = min (idiv (num, fd), 255.0);\n"
    "    if (k == 0) c.r = v; else if (k == 1) c.g = v; else c.b = v;\n"
    "  }\n"
    "  fragColor = vec4 (c, fa) / 255.0;\n"
    "}\n";

static const gchar *ov_vert_modern =
    "in vec4 a_position;\n"
    "in vec2 a_texcoord;\n"
    "out vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";
static const gchar *ov_vert_legacy =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texcoord;\n"
    "varying vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";

static const gchar *ov_frag_prologue_modern =
    "in vec2 v_texcoord;\n"
    "out vec4 fragColor;\n"
    "#define TEX2D texture\n";
static const gchar *ov_frag_prologue_legacy =
    "varying vec2 v_texcoord;\n"
    "#define fragColor gl_FragColor\n"
    "#define TEX2D texture2D\n";

static GstGLShader *
gst_gl_gcc_overlay_build_shader (GstGLContext * context, GError ** error)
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
    vert_src = ov_vert_modern;
    frag_prologue = ov_frag_prologue_modern;
  } else {
    version = GST_GLSL_VERSION_120;
    profile = GST_GLSL_PROFILE_COMPATIBILITY;
    version_line = "#version 120\n";
    vert_src = ov_vert_legacy;
    frag_prologue = ov_frag_prologue_legacy;
  }

  vert = g_strconcat (version_line, vert_src, NULL);
  frag = g_strconcat (version_line, frag_prologue, ov_frag_body, NULL);

  vert_stage = gst_glsl_stage_new_with_string (context, GL_VERTEX_SHADER,
      version, profile, vert);
  frag_stage = gst_glsl_stage_new_with_string (context, GL_FRAGMENT_SHADER,
      version, profile, frag);
  g_free (vert);
  g_free (frag);

  return gst_gl_shader_new_link_with_stages (context, error,
      vert_stage, frag_stage, NULL);
}

/* ------------------------------------------------------------------ */
/* image decode (app thread) / upload (GL thread)                      */
/* ------------------------------------------------------------------ */

/* Decodes @location like the CPU element (gdk_pixbuf_new_from_file, alpha
 * added as 255 when missing) into tightly packed RGBA. Call WITHOUT the lock. */
static guint8 *
gcc_overlay_decode (const gchar * location, gint * w, gint * h, GError ** err)
{
  GdkPixbuf *pb = gdk_pixbuf_new_from_file (location, err);
  GdkPixbuf *with_alpha = NULL;
  guint8 *out;
  gint width, height, stride, n_ch;
  const guint8 *src;

  if (!pb)
    return NULL;
  if (!gdk_pixbuf_get_has_alpha (pb)) {
    with_alpha = gdk_pixbuf_add_alpha (pb, FALSE, 0, 0, 0);
    g_object_unref (pb);
    pb = with_alpha;
    if (!pb) {
      g_set_error (err, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_FAILED,
          "could not add alpha");
      return NULL;
    }
  }
  width = gdk_pixbuf_get_width (pb);
  height = gdk_pixbuf_get_height (pb);
  stride = gdk_pixbuf_get_rowstride (pb);
  n_ch = gdk_pixbuf_get_n_channels (pb);
  src = gdk_pixbuf_get_pixels (pb);
  if (n_ch != 4 || gdk_pixbuf_get_bits_per_sample (pb) != 8 || width < 1 ||
      height < 1) {
    g_set_error (err, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_FAILED,
        "unsupported pixbuf layout");
    g_object_unref (pb);
    return NULL;
  }
  out = g_malloc ((gsize) width * height * 4);
  for (gint y = 0; y < height; y++)
    memcpy (out + (gsize) y * width * 4, src + (gsize) y * stride,
        (gsize) width * 4);
  g_object_unref (pb);
  *w = width;
  *h = height;
  return out;
}

static void
gst_gl_gcc_overlay_upload (GstGLGccOverlay * self, GstGLContext * context)
{
  const GstGLFuncs *gl = context->gl_vtable;
  guint8 *data;
  gint w, h, max_tex = 0;

  g_mutex_lock (&self->lock);
  if (self->reload && !self->img_dirty && self->location) {
    gchar *loc = g_strdup (self->location);
    gint rw = 0, rh = 0;
    guint8 *px;

    self->reload = FALSE;
    g_mutex_unlock (&self->lock);
    px = gcc_overlay_decode (loc, &rw, &rh, NULL);
    g_free (loc);
    g_mutex_lock (&self->lock);
    if (px && !self->img_dirty) {
      g_free (self->pixels);
      self->pixels = px;
      self->img_w = rw;
      self->img_h = rh;
      self->img_dirty = TRUE;
    } else {
      g_free (px);
    }
  }
  self->reload = FALSE;
  if (!self->img_dirty) {
    g_mutex_unlock (&self->lock);
    return;
  }
  self->img_dirty = FALSE;
  w = self->img_w;
  h = self->img_h;
  data = self->pixels;
  self->pixels = NULL;          /* the GL thread owns it now */
  g_mutex_unlock (&self->lock);

  if (!data) {
    if (self->img_tex) {
      gl->DeleteTextures (1, &self->img_tex);
      self->img_tex = 0;
    }
    return;
  }

  gl->GetIntegerv (GL_MAX_TEXTURE_SIZE, &max_tex);
  if (max_tex > 0 && (w > max_tex || h > max_tex)) {
    GST_ELEMENT_WARNING (self, RESOURCE, FAILED, (NULL),
        ("overlay image %dx%d exceeds the GL texture limit %d; not drawn", w,
            h, max_tex));
    g_free (data);
    if (self->img_tex) {
      gl->DeleteTextures (1, &self->img_tex);
      self->img_tex = 0;
    }
    return;
  }

  if (!self->img_tex)
    gl->GenTextures (1, &self->img_tex);
  gl->ActiveTexture (GL_TEXTURE2);
  gl->BindTexture (GL_TEXTURE_2D, self->img_tex);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  gl->PixelStorei (GL_UNPACK_ALIGNMENT, 1);
  gl->TexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA,
      GL_UNSIGNED_BYTE, data);
  gl->PixelStorei (GL_UNPACK_ALIGNMENT, 4);
  gl->ActiveTexture (GL_TEXTURE0);
  self->tex_w = w;
  self->tex_h = h;
  g_free (data);
  GST_INFO_OBJECT (self, "uploaded %dx%d overlay image as texture %u", w, h,
      self->img_tex);
}

/* ------------------------------------------------------------------ */
/* render                                                              */
/* ------------------------------------------------------------------ */

static inline gint
gcc_overlay_d2i (gdouble d)
{
  return (gint) CLAMP (d, -1073741824.0, 1073741823.0);
}

static gboolean
gst_gl_gcc_overlay_filter_texture (GstGLFilter * filter, GstGLMemory * in,
    GstGLMemory * out)
{
  GstGLGccOverlay *self = GST_GL_GCC_OVERLAY (filter);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  const GstGLFuncs *gl = context->gl_vtable;
  gint vw = GST_VIDEO_INFO_WIDTH (&filter->in_info);
  gint vh = GST_VIDEO_INFO_HEIGHT (&filter->in_info);
  gint mode, off_x, off_y, ow, oh, x, y, width, height;
  gdouble rel_x, rel_y, coef_x, coef_y, alpha;
  gboolean enabled;
  gint galpha, divisor;
  gint xinc = 0, yinc = 0;
  gboolean scaled;

  /* Keyframed properties must be synced against the buffer actually being
   * rendered, on the GL thread, on its STREAM time (see gstglbrightcontrast.c). */
  {
    GstClockTime pts = GST_BUFFER_PTS (filter->inbuf);
    GstClockTime st = gst_segment_to_stream_time (
        &GST_BASE_TRANSFORM (filter)->segment, GST_FORMAT_TIME, pts);
    gst_object_sync_values (GST_OBJECT (self),
        GST_CLOCK_TIME_IS_VALID (st) ? st : pts);
  }

  if (!self->shader) {
    GError *err = NULL;
    self->shader = gst_gl_gcc_overlay_build_shader (context, &err);
    if (!self->shader) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("failed to compile overlay shader: %s", err ? err->message : "unknown"));
      g_clear_error (&err);
      return FALSE;
    }
  }

  gst_gl_gcc_overlay_upload (self, context);

  g_mutex_lock (&self->lock);
  mode = self->positioning_mode;
  off_x = self->offset_x;
  off_y = self->offset_y;
  rel_x = self->relative_x;
  rel_y = self->relative_y;
  coef_x = self->coef_x;
  coef_y = self->coef_y;
  ow = self->overlay_width;
  oh = self->overlay_height;
  alpha = self->alpha;
  divisor = self->preview_divisor;
  g_mutex_unlock (&self->lock);

  enabled = self->img_tex != 0 && alpha != 0.0;
  /* the CPU element's own position maths (gst_gdk_pixbuf_overlay_update_composition) */
  width = ow ? ow : self->tex_w;
  height = oh ? oh : self->tex_h;
  /* Reduced size preview: the frame is 1/N size here, while the sizes and
   * offsets are in full size pixels. */
  if (divisor > 1) {
    off_x = (gint) round ((gdouble) off_x / divisor);
    off_y = (gint) round ((gdouble) off_y / divisor);
    if (width > 0)
      width = MAX (1, (gint) round ((gdouble) width / divisor));
    if (height > 0)
      height = MAX (1, (gint) round ((gdouble) height / divisor));
  }
  /* double arithmetic + clamp: extreme offsets/sizes must not overflow int */
  if (mode == GCC_OVERLAY_POS_ABSOLUTE) {
    x = gcc_overlay_d2i ((gdouble) off_x + (rel_x * width) + (coef_x * vw));
    y = gcc_overlay_d2i ((gdouble) off_y + (rel_y * height) + (coef_y * vh));
  } else {
    x = gcc_overlay_d2i (off_x < 0 ?
        (gdouble) vw + off_x - width + (rel_x * vw) : off_x + (rel_x * vw));
    y = gcc_overlay_d2i (off_y < 0 ?
        (gdouble) vh + off_y - height + (rel_y * vh) : off_y + (rel_y * vh));
  }
  if (enabled && ((gint64) x + width <= 0 || (gint64) y + height <= 0 ||
          x >= vw || y >= vh))
    enabled = FALSE;
  scaled = width != self->tex_w || height != self->tex_h;
  /* x/y increments of gst_video_blend_scale_linear_RGBA (16.16 fixed point) */
  if (scaled) {
    if (width != 1 && self->tex_w != 1)
      xinc = (((self->tex_w - 1) << 16) / (width - 1)) - 1;
    if (height != 1 && self->tex_h != 1)
      yinc = (((self->tex_h - 1) << 16) / (height - 1)) - 1;
    xinc = MAX (xinc, 0);
    yinc = MAX (yinc, 0);
  }
  galpha = (gint) (255.0 * alpha);   /* global_alpha_val in gst_video_blend */

  gst_gl_shader_use (self->shader);

  gl->ActiveTexture (GL_TEXTURE2);
  gl->BindTexture (GL_TEXTURE_2D, self->img_tex ? self->img_tex :
      gst_gl_memory_get_texture_id (in));
  gl->ActiveTexture (GL_TEXTURE0);
  gst_gl_shader_set_uniform_1i (self->shader, "img", 2);
  gst_gl_shader_set_uniform_2f (self->shader, "vsize", (gfloat) vw, (gfloat) vh);
  gst_gl_shader_set_uniform_4f (self->shader, "rect", (gfloat) x, (gfloat) y,
      (gfloat) width, (gfloat) height);
  gst_gl_shader_set_uniform_2f (self->shader, "isize",
      (gfloat) MAX (self->tex_w, 1), (gfloat) MAX (self->tex_h, 1));
  gst_gl_shader_set_uniform_4f (self->shader, "xinc", scaled ? 1.0f : 0.0f,
      (gfloat) (xinc >> 8), (gfloat) (xinc & 255), (gfloat) galpha);
  gst_gl_shader_set_uniform_2f (self->shader, "yinc", (gfloat) (yinc >> 8),
      (gfloat) (yinc & 255));
  gst_gl_shader_set_uniform_1f (self->shader, "enabled", enabled ? 1.0f : 0.0f);

  gst_gl_filter_render_to_target_with_shader (filter, in, out, self->shader);
  return TRUE;
}

static void
gst_gl_gcc_overlay_gl_stop (GstGLBaseFilter * base)
{
  GstGLGccOverlay *self = GST_GL_GCC_OVERLAY (base);
  const GstGLFuncs *gl = base->context ? base->context->gl_vtable : NULL;

  if (self->img_tex && gl) {
    gl->DeleteTextures (1, &self->img_tex);
    self->img_tex = 0;
  }
  if (self->shader) {
    gst_object_unref (self->shader);
    self->shader = NULL;
  }
  /* A new GL context needs the image again; the decoded pixels were handed
   * to the GL thread at upload, so decode again lazily from location. */
  g_mutex_lock (&self->lock);
  self->reload = self->location != NULL || self->pixels != NULL;
  if (self->pixels)
    self->img_dirty = TRUE;
  g_mutex_unlock (&self->lock);

  GST_GL_BASE_FILTER_CLASS (gst_gl_gcc_overlay_parent_class)->gl_stop (base);
}

/* ------------------------------------------------------------------ */
/* properties                                                          */
/* ------------------------------------------------------------------ */

static void
gst_gl_gcc_overlay_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstGLGccOverlay *self = GST_GL_GCC_OVERLAY (object);

  if (prop_id == PROP_LOCATION) {
    /* Decode outside the lock (blocking, like the CPU element, which loads in
     * its set_property). A failed load keeps the previous image. */
    gchar *loc = g_value_dup_string (value);
    GError *err = NULL;
    gint w = 0, h = 0;
    guint8 *px = loc ? gcc_overlay_decode (loc, &w, &h, &err) : NULL;

    if (loc && !px) {
      GST_ERROR_OBJECT (self, "Could not load overlay image: %s",
          err ? err->message : "unknown");
    }
    g_clear_error (&err);
    g_mutex_lock (&self->lock);
    g_free (self->location);
    self->location = loc;
    if (px) {
      g_free (self->pixels);
      self->pixels = px;
      self->img_w = w;
      self->img_h = h;
      self->img_dirty = TRUE;
    }
    g_mutex_unlock (&self->lock);
    return;
  }

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_POSITIONING_MODE:
      self->positioning_mode = g_value_get_enum (value);
      break;
    case PROP_OFFSET_X:
      self->offset_x = g_value_get_int (value);
      break;
    case PROP_OFFSET_Y:
      self->offset_y = g_value_get_int (value);
      break;
    case PROP_RELATIVE_X:
      self->relative_x = g_value_get_double (value);
      break;
    case PROP_RELATIVE_Y:
      self->relative_y = g_value_get_double (value);
      break;
    case PROP_COEF_X:
      self->coef_x = g_value_get_double (value);
      break;
    case PROP_COEF_Y:
      self->coef_y = g_value_get_double (value);
      break;
    case PROP_OVERLAY_WIDTH:
      self->overlay_width = g_value_get_int (value);
      break;
    case PROP_OVERLAY_HEIGHT:
      self->overlay_height = g_value_get_int (value);
      break;
    case PROP_PREVIEW_DIVISOR:
      self->preview_divisor = g_value_get_int (value);
      break;
    case PROP_ALPHA:
      self->alpha = g_value_get_double (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_gcc_overlay_get_property (GObject * object, guint prop_id,
    GValue * value, GParamSpec * pspec)
{
  GstGLGccOverlay *self = GST_GL_GCC_OVERLAY (object);

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_LOCATION:
      g_value_set_string (value, self->location);
      break;
    case PROP_POSITIONING_MODE:
      g_value_set_enum (value, self->positioning_mode);
      break;
    case PROP_OFFSET_X:
      g_value_set_int (value, self->offset_x);
      break;
    case PROP_OFFSET_Y:
      g_value_set_int (value, self->offset_y);
      break;
    case PROP_RELATIVE_X:
      g_value_set_double (value, self->relative_x);
      break;
    case PROP_RELATIVE_Y:
      g_value_set_double (value, self->relative_y);
      break;
    case PROP_COEF_X:
      g_value_set_double (value, self->coef_x);
      break;
    case PROP_COEF_Y:
      g_value_set_double (value, self->coef_y);
      break;
    case PROP_OVERLAY_WIDTH:
      g_value_set_int (value, self->overlay_width);
      break;
    case PROP_OVERLAY_HEIGHT:
      g_value_set_int (value, self->overlay_height);
      break;
    case PROP_PREVIEW_DIVISOR:
      g_value_set_int (value, self->preview_divisor);
      break;
    case PROP_ALPHA:
      g_value_set_double (value, self->alpha);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_gcc_overlay_finalize (GObject * object)
{
  GstGLGccOverlay *self = GST_GL_GCC_OVERLAY (object);

  g_free (self->location);
  g_free (self->pixels);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_gl_gcc_overlay_parent_class)->finalize (object);
}

static void
gst_gl_gcc_overlay_class_init (GstGLGccOverlayClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  const GParamFlags ctl = GST_PARAM_CONTROLLABLE | GST_PARAM_MUTABLE_PLAYING |
      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS;

  gobject_class->set_property = gst_gl_gcc_overlay_set_property;
  gobject_class->get_property = gst_gl_gcc_overlay_get_property;
  gobject_class->finalize = gst_gl_gcc_overlay_finalize;

  g_object_class_install_property (gobject_class, PROP_LOCATION,
      g_param_spec_string ("location", "location",
          "Location of image file to overlay", NULL, ctl));
  g_object_class_install_property (gobject_class, PROP_OFFSET_X,
      g_param_spec_int ("offset-x", "X Offset",
          "For positive value, horizontal offset of overlay image in pixels from"
          " left of video image. For negative value, horizontal offset of overlay"
          " image in pixels from right of video image", G_MININT, G_MAXINT, 0,
          ctl));
  g_object_class_install_property (gobject_class, PROP_OFFSET_Y,
      g_param_spec_int ("offset-y", "Y Offset",
          "For positive value, vertical offset of overlay image in pixels from"
          " top of video image. For negative value, vertical offset of overlay"
          " image in pixels from bottom of video image", G_MININT, G_MAXINT, 0,
          ctl));
  g_object_class_install_property (gobject_class, PROP_RELATIVE_X,
      g_param_spec_double ("relative-x", "Relative X Offset",
          "Horizontal offset of overlay image in fractions of video image "
          "width, from top-left corner of video image"
          " (in relative positioning)", -1.0, 1.0, 0.0, ctl));
  g_object_class_install_property (gobject_class, PROP_RELATIVE_Y,
      g_param_spec_double ("relative-y", "Relative Y Offset",
          "Vertical offset of overlay image in fractions of video image "
          "height, from top-left corner of video image"
          " (in relative positioning)", -1.0, 1.0, 0.0, ctl));
  g_object_class_install_property (gobject_class, PROP_OVERLAY_WIDTH,
      g_param_spec_int ("overlay-width", "Overlay Width",
          "Width of overlay image in pixels (0 = same as overlay image)", 0,
          G_MAXINT, 0, ctl));
  g_object_class_install_property (gobject_class, PROP_OVERLAY_HEIGHT,
      g_param_spec_int ("overlay-height", "Overlay Height",
          "Height of overlay image in pixels (0 = same as overlay image)", 0,
          G_MAXINT, 0, ctl));
  g_object_class_install_property (gobject_class, PROP_ALPHA,
      g_param_spec_double ("alpha", "Alpha", "Global alpha of overlay image",
          0.0, 1.0, 1.0, ctl));
  g_object_class_install_property (gobject_class, PROP_PREVIEW_DIVISOR,
      g_param_spec_int ("preview-divisor", "Preview divisor",
          "The incoming frame is 1/N of the size the pixel properties refer to",
          1, 16, 1, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_POSITIONING_MODE,
      g_param_spec_enum ("positioning-mode", "Positioning mode",
          "Positioning mode of offset-x and offset-y properties",
          GCC_TYPE_OVERLAY_POSITIONING_MODE, GCC_OVERLAY_POS_RELATIVE_TO_EDGES,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_COEF_X,
      g_param_spec_double ("coef-x", "Relative X Offset",
          "Horizontal offset of overlay image in fractions of video image "
          "width, from top-left corner of video image (absolute positioning)",
          -1.0, 1.0, 0.0, ctl));
  g_object_class_install_property (gobject_class, PROP_COEF_Y,
      g_param_spec_double ("coef-y", "Relative Y Offset",
          "Vertical offset of overlay image in fractions of video image "
          "height, from top-left corner of video image (absolute positioning)",
          -1.0, 1.0, 0.0, ctl));

  gst_element_class_set_static_metadata (element_class,
      "Image overlay (GPU)", "Filter/Effect/Video",
      "gdkpixbufoverlay-compatible image overlay on the GPU",
      "GPU Cine Studio");

  GST_GL_BASE_FILTER_CLASS (klass)->gl_stop = gst_gl_gcc_overlay_gl_stop;
  GST_GL_FILTER_CLASS (klass)->filter_texture =
      gst_gl_gcc_overlay_filter_texture;

  gst_gl_filter_add_rgba_pad_templates (GST_GL_FILTER_CLASS (klass));
}

static void
gst_gl_gcc_overlay_init (GstGLGccOverlay * self)
{
  g_mutex_init (&self->lock);
  self->positioning_mode = GCC_OVERLAY_POS_RELATIVE_TO_EDGES;
  self->alpha = 1.0;
  self->preview_divisor = 1;
}

gboolean
gst_gl_overlay_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_gl_gcc_overlay_debug, "gccoverlay", 0,
      "GPU image overlay");
  return gst_element_register (NULL, "gccoverlay", GST_RANK_NONE,
      GST_TYPE_GL_GCC_OVERLAY);
}
