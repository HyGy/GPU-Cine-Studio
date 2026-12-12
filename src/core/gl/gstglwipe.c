/* GPU Cine Studio - "gccwipe": GPU version of GStreamer's smptealpha.
 *
 * smptealpha turns an SMPTE wipe into a per-pixel alpha: a mask of 0..2^depth
 * values is drawn once per (type, invert, depth, width, height) and, per
 * frame, alpha_out = alpha_in * clamp (mask - (pos - border), 0, border) /
 * border with pos = (2^depth + border) * position; RGB is untouched. The
 * application never uses a border (hard edge), where this is just
 * "alpha_out = mask >= pos ? alpha_in : 0".
 *
 * gccwipe does the same on the GPU, bit for bit, by NOT re-deriving the
 * shapes analytically: the mask comes from the very same CPU code as
 * smptealpha (src/core/gl/wipemask/, a verbatim copy of GStreamer's smpte
 * plug-in sources), is drawn once, packed into an RGBA8 texture (R = (v+1) >> 16,
 * G = (v+1) >> 8, B = (v+1) & 255; v+1 so the -1 that inverting 2^depth + 1
 * gives is representable), so every channel is an integer 0..255 that any GL
 * or GLES implementation stores and reads back exactly, and uploaded once
 * per transition. Per frame the fragment shader only compares the three mask
 * bytes with the three bytes of pos (computed on the CPU with smptealpha's
 * own expression) and multiplies the alpha. A border > 0 uses float maths and
 * may differ from smptealpha's integer maths by one level of alpha.
 *
 * Interface = smptealpha's: "type" (gint, the GstSMPTEAlphaTransitionType
 * value), "border", "depth", "position" (controllable, synced on the buffer's
 * stream time like smptealpha), "invert" (controllable). GES drives it
 * unchanged (patches/ges-gl-mode.patch). With position 0 and invert FALSE
 * the element is an exact copy of its input, which is how GES uses it for
 * plain dissolves.
 *
 * Threading: property writes (any thread) only update the fields and bump
 * `serial` under `lock`; the mask is (re)built outside the lock from a copy
 * of the parameters, on the streaming thread in set_caps (so the first frame
 * does not pay for it) and, after a type/invert/depth change, on the GL
 * thread in filter_texture. The texture lives on the GL thread only and is
 * freed in gl_stop.
 */

#include "gstglwipe.h"

#include <string.h>
#include <gst/gl/gstglfuncs.h>
#include <gst/gl/gstglshaderstrings.h>

#include "wipemask/gstmask.h"

GST_DEBUG_CATEGORY_STATIC (gst_gl_wipe_debug);
#define GST_CAT_DEFAULT gst_gl_wipe_debug

#define DEFAULT_TYPE 1
#define DEFAULT_BORDER 0
#define DEFAULT_DEPTH 16
#define DEFAULT_POSITION 0.0
#define DEFAULT_INVERT FALSE
/* The mask is packed into 24 bits (3 bytes), and the value 2^depth itself
 * must fit: depth 23 at most (smptealpha allows 24, nothing uses > 16). */
#define MAX_DEPTH 23

enum
{
  PROP_0,
  PROP_TYPE,
  PROP_BORDER,
  PROP_DEPTH,
  PROP_POSITION,
  PROP_INVERT,
};

struct _GstGLWipe
{
  GstGLFilter parent;

  GMutex lock;
  /* properties, under lock */
  gint type;
  gint border;
  gint depth;
  gdouble position;
  gboolean invert;
  /* negotiated size, under lock */
  gint width, height;
  /* bumped (under lock) whenever the mask inputs change; 0 never used */
  guint serial;
  /* a mask built for `pending_serial`, not uploaded yet, under lock */
  GstMask *pending_mask;
  guint pending_serial;

  /* GL thread only */
  GstGLShader *shader;
  guint mask_tex;
  guint tex_serial;
};

G_DEFINE_TYPE (GstGLWipe, gst_gl_wipe, GST_TYPE_GL_FILTER)

/* ------------------------------------------------------------------ */
/* Shader                                                              */
/* ------------------------------------------------------------------ */

static const gchar *wipe_frag_body =
    "uniform sampler2D tex;\n"
    "uniform sampler2D mask;\n"
    "uniform vec3 posb;\n"      /* bytes of pos + 1, integer valued */
    "uniform float soft;\n"     /* 0: hard edge (border 0), 1: border > 0 */
    "uniform float minv;\n"     /* pos - border */
    "uniform float maxv;\n"     /* pos */
    "uniform float bord;\n"     /* border, >= 1 */
    "void main (void)\n"
    "{\n"
    "  vec4 src = TEX2D (tex, v_texcoord);\n"
    "  vec3 m = floor (TEX2D (mask, v_texcoord).rgb * 255.0 + 0.5);\n"
    "  if (soft < 0.5) {\n"
    /* mask >= pos, compared byte by byte: all values <= 255, exact even at
     * mediump */
    "    bool ge = m.r > posb.r || (m.r == posb.r &&\n"
    "        (m.g > posb.g || (m.g == posb.g && m.b >= posb.b)));\n"
    "    fragColor = vec4 (src.rgb, ge ? src.a : 0.0);\n"
    "  } else {\n"
    "    float v = m.r * 65536.0 + m.g * 256.0 + m.b - 1.0;\n"
    "    float c = clamp (v, minv, maxv) - minv;\n"
    "    float a255 = floor (src.a * 255.0 + 0.5);\n"
    "    float ao = floor (a255 * c / bord + 0.0001);\n"
    "    fragColor = vec4 (src.rgb, ao / 255.0);\n"
    "  }\n"
    "}\n";

static const gchar *wipe_vert_modern =
    "in vec4 a_position;\n"
    "in vec2 a_texcoord;\n"
    "out vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";
static const gchar *wipe_vert_legacy =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texcoord;\n"
    "varying vec2 v_texcoord;\n"
    "void main (void)\n"
    "{\n"
    "  gl_Position = a_position;\n" "  v_texcoord = a_texcoord;\n" "}\n";

static const gchar *wipe_frag_prologue_modern =
    "in vec2 v_texcoord;\n"
    "out vec4 fragColor;\n"
    "#define TEX2D texture\n";
static const gchar *wipe_frag_prologue_legacy =
    "varying vec2 v_texcoord;\n"
    "#define fragColor gl_FragColor\n"
    "#define TEX2D texture2D\n";

static GstGLShader *
gst_gl_wipe_build_shader (GstGLContext * context, GError ** error)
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
    vert_src = wipe_vert_modern;
    frag_prologue = wipe_frag_prologue_modern;
  } else if (gst_gl_context_check_gl_version (context, GST_GL_API_GLES2, 2, 0)
      && !gst_gl_context_check_gl_version (context, GST_GL_API_OPENGL, 2, 0)) {
    /* OpenGL ES: GLSL ES 100 (also accepted by ES 3.x contexts). The desktop
     * "#version 120" below is not valid in an ES context. The hard-edge
     * compare only handles values <= 255 (exact at any precision); the
     * border > 0 path needs highp, used where the GPU has it. */
    version = GST_GLSL_VERSION_100;
    profile = GST_GLSL_PROFILE_ES;
    version_line = "#version 100\n";
    frag_precision = "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
        "precision highp float;\n"
        "#else\n" "precision mediump float;\n" "#endif\n";
    vert_src = wipe_vert_legacy;
    frag_prologue = wipe_frag_prologue_legacy;
  } else {
    version = GST_GLSL_VERSION_120;
    profile = GST_GLSL_PROFILE_COMPATIBILITY;
    version_line = "#version 120\n";
    vert_src = wipe_vert_legacy;
    frag_prologue = wipe_frag_prologue_legacy;
  }

  vert = g_strconcat (version_line, vert_src, NULL);
  frag = g_strconcat (version_line, frag_precision, frag_prologue,
      wipe_frag_body, NULL);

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
/* Mask                                                                */
/* ------------------------------------------------------------------ */

static gboolean
gst_gl_wipe_type_known (gint type)
{
  const GList *l;

  gcc_wipemask_init ();
  for (l = gcc_wipemask_get_definitions (); l; l = l->next)
    if (((const GstMaskDefinition *) l->data)->type == type)
      return TRUE;
  return FALSE;
}

/* Draws the smptealpha mask and packs it into RGBA8 in place (a guint32 per
 * pixel before and after): R = (v+1) >> 16, G = (v+1) >> 8, B = (v+1), A = 255.
 *
 * This is gst_mask_factory_new() (gstmask.c) with two differences, both about
 * pixels the upstream drawing code leaves undrawn:
 *   - upstream g_malloc()s the mask without clearing it, and for 27 of the 64
 *     types (bar-wipe-tb, box wipes, diagonals, barn doors, iris, ...) the
 *     last row is never written - for barn-door-v/h (and a few others) at odd
 *     sizes also the last column - so smptealpha shows whatever the heap held
 *     there (a different 1-pixel line every run). Here the buffer is
 *     pre-filled with a sentinel and every undrawn pixel takes the value of
 *     its left neighbour if that was drawn, else of the pixel above, so the
 *     line follows the shape and is the same in the preview and the export.
 *   - invert is done in signed arithmetic like smptealpha reads it ("gint
 *     value = *maskp"): 2^depth - 65537 is -1 there, not 4294967295. */
#define MASK_UNDRAWN 0xffffffffu

static GstMask *
gst_gl_wipe_build_mask (gint type, gboolean invert, gint depth, gint width,
    gint height)
{
  const GstMaskDefinition *def = NULL;
  const GList *l;
  GstMask *mask;
  guint32 *data;
  gint x, y;
  gsize i, n;
  gint max = 1 << depth;

  if ((guint64) width * (guint64) height * sizeof (guint32) > G_MAXUINT)
    return NULL;

  gcc_wipemask_init ();
  for (l = gcc_wipemask_get_definitions (); l; l = l->next)
    if (((const GstMaskDefinition *) l->data)->type == type)
      def = l->data;
  if (!def)
    return NULL;

  mask = g_new0 (GstMask, 1);
  mask->type = def->type;
  mask->bpp = depth;
  mask->width = width;
  mask->height = height;
  mask->destroy_func = def->destroy_func;
  mask->user_data = def->user_data;
  n = (gsize) width * (gsize) height;
  mask->data = data = g_malloc (n * sizeof (guint32));
  for (i = 0; i < n; i++)
    data[i] = MASK_UNDRAWN;

  if (width >= 2 && height >= 2) {
    def->draw_func (mask);
  } else {
    /* The drawing code asserts on a 1-pixel dimension; nothing real is this
     * small, a plain left-to-right ramp keeps the element alive. */
    for (i = 0; i < n; i++)
      data[i] = (guint32) (((guint64) (i % width) * max) / width);
  }

  /* fill the undrawn pixels (raster order: left and up are final by now) */
  {
    guint8 *drawn = g_malloc (n);

    for (i = 0; i < n; i++)
      drawn[i] = data[i] != MASK_UNDRAWN;
    for (y = 0; y < height; y++)
      for (x = 0; x < width; x++) {
        gsize p = (gsize) y * width + x;

        if (drawn[p])
          continue;
        if (x > 0 && drawn[p - 1])
          data[p] = data[p - 1];
        else if (y > 0)
          data[p] = data[p - width];
        else if (x > 0)
          data[p] = data[p - 1];
        else
          data[p] = 0;
      }
    g_free (drawn);
  }

  for (i = 0; i < n; i++) {
    gint v = (gint) data[i];
    guint8 *p = (guint8 *) & data[i];

    if (invert)
      v = max - v;
    /* Stored as v + 1 so the -1 above is representable (and below every
     * position, as in smptealpha): the shader compares with pos + 1. */
    v = CLAMP (v + 1, 0, 0xffffff);
    p[0] = v >> 16;
    p[1] = (v >> 8) & 0xff;
    p[2] = v & 0xff;
    p[3] = 0xff;
  }
  return mask;
}

/* Makes sure a mask for the current parameters exists (pending, or already on
 * the GPU). May run the (slow for clock wipes) drawing, never under the lock. */
static gboolean
gst_gl_wipe_prepare_mask (GstGLWipe * self)
{
  for (;;) {
    gint type, depth, width, height;
    gboolean invert;
    guint want;
    GstMask *mask;
    gint64 t0;

    g_mutex_lock (&self->lock);
    want = self->serial;
    if (self->width <= 0 || self->height <= 0 ||
        self->tex_serial == want ||
        (self->pending_mask && self->pending_serial == want)) {
      g_mutex_unlock (&self->lock);
      return TRUE;
    }
    type = self->type;
    invert = self->invert;
    depth = self->depth;
    width = self->width;
    height = self->height;
    g_mutex_unlock (&self->lock);

    t0 = g_get_monotonic_time ();
    mask = gst_gl_wipe_build_mask (type, invert, depth, width, height);
    if (!mask) {
      GST_ERROR_OBJECT (self, "failed to draw mask for type %d, %dx%d", type,
          width, height);
      return FALSE;
    }
    GST_INFO_OBJECT (self, "mask type %d invert %d depth %d %dx%d drawn in "
        "%.1f ms", type, invert, depth, width, height,
        (g_get_monotonic_time () - t0) / 1000.0);

    g_mutex_lock (&self->lock);
    if (self->serial != want) {
      /* parameters changed while drawing: throw it away and go again */
      g_mutex_unlock (&self->lock);
      gcc_wipemask_destroy (mask);
      continue;
    }
    if (self->pending_mask)
      gcc_wipemask_destroy (self->pending_mask);
    self->pending_mask = mask;
    self->pending_serial = want;
    g_mutex_unlock (&self->lock);
    return TRUE;
  }
}

static void
gst_gl_wipe_upload_mask (GstGLWipe * self, GstGLContext * context)
{
  const GstGLFuncs *gl = context->gl_vtable;
  GstMask *mask;
  guint serial;

  g_mutex_lock (&self->lock);
  mask = self->pending_mask;
  serial = self->pending_serial;
  self->pending_mask = NULL;
  g_mutex_unlock (&self->lock);
  if (!mask)
    return;

  if (!self->mask_tex)
    gl->GenTextures (1, &self->mask_tex);
  gl->ActiveTexture (GL_TEXTURE0);
  gl->BindTexture (GL_TEXTURE_2D, self->mask_tex);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl->TexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  gl->PixelStorei (GL_UNPACK_ALIGNMENT, 4);
  gl->TexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, mask->width, mask->height, 0,
      GL_RGBA, GL_UNSIGNED_BYTE, mask->data);
  g_mutex_lock (&self->lock);
  self->tex_serial = serial;
  g_mutex_unlock (&self->lock);
  GST_INFO_OBJECT (self, "uploaded %dx%d mask (serial %u) as texture %u",
      mask->width, mask->height, serial, self->mask_tex);
  gcc_wipemask_destroy (mask);
}

/* ------------------------------------------------------------------ */
/* GstGLFilter                                                         */
/* ------------------------------------------------------------------ */

static gboolean
gst_gl_wipe_set_caps (GstGLFilter * filter, GstCaps * incaps G_GNUC_UNUSED,
    GstCaps * outcaps G_GNUC_UNUSED)
{
  GstGLWipe *self = GST_GL_WIPE (filter);
  gint w = GST_VIDEO_INFO_WIDTH (&filter->out_info);
  gint h = GST_VIDEO_INFO_HEIGHT (&filter->out_info);

  g_mutex_lock (&self->lock);
  if (self->width != w || self->height != h) {
    self->width = w;
    self->height = h;
    self->serial++;
  }
  g_mutex_unlock (&self->lock);

  /* Draw now, on the streaming thread, so the first frame is not delayed. */
  return gst_gl_wipe_prepare_mask (self);
}

static gboolean
gst_gl_wipe_filter_texture (GstGLFilter * filter, GstGLMemory * in,
    GstGLMemory * out)
{
  GstGLWipe *self = GST_GL_WIPE (filter);
  GstGLContext *context = GST_GL_BASE_FILTER (filter)->context;
  const GstGLFuncs *gl = context->gl_vtable;
  gdouble position;
  gint border, depth, pos, min, eff_border;

  /* Keyframed properties are synced against the buffer actually rendered, on
   * the GL thread, on its STREAM time (as smptealpha does and as GES'
   * controllers are defined) - see the notes in gstglbrightcontrast.c. */
  {
    GstClockTime pts = GST_BUFFER_PTS (filter->inbuf);
    GstClockTime st = gst_segment_to_stream_time (
        &GST_BASE_TRANSFORM (filter)->segment, GST_FORMAT_TIME, pts);
    gst_object_sync_values (GST_OBJECT (self),
        GST_CLOCK_TIME_IS_VALID (st) ? st : pts);
  }

  if (!self->shader) {
    GError *err = NULL;
    self->shader = gst_gl_wipe_build_shader (context, &err);
    if (!self->shader) {
      GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND, (NULL),
          ("failed to compile wipe shader: %s", err ? err->message : "unknown"));
      g_clear_error (&err);
      return FALSE;
    }
  }

  if (!gst_gl_wipe_prepare_mask (self)) {
    GST_ELEMENT_ERROR (self, RESOURCE, FAILED, (NULL), ("no wipe mask"));
    return FALSE;
  }
  gst_gl_wipe_upload_mask (self, context);

  g_mutex_lock (&self->lock);
  position = self->position;
  border = self->border;
  depth = self->depth;
  g_mutex_unlock (&self->lock);

  /* smptealpha: ((1 << depth) + border) * position, converted to gint */
  pos = (gint) (((gdouble) (1 << depth) + border) * position);
  eff_border = border == 0 ? 1 : border;
  min = pos - eff_border;

  gst_gl_shader_use (self->shader);
  gl->ActiveTexture (GL_TEXTURE0);
  gl->BindTexture (GL_TEXTURE_2D, self->mask_tex);
  gst_gl_shader_set_uniform_1i (self->shader, "mask", 0);
  gst_gl_shader_set_uniform_3f (self->shader, "posb",
      (gfloat) (((pos + 1) >> 16) & 0xff), (gfloat) (((pos + 1) >> 8) & 0xff),
      (gfloat) ((pos + 1) & 0xff));
  gst_gl_shader_set_uniform_1f (self->shader, "soft", border > 0 ? 1.0f : 0.0f);
  gst_gl_shader_set_uniform_1f (self->shader, "minv", (gfloat) min);
  gst_gl_shader_set_uniform_1f (self->shader, "maxv", (gfloat) pos);
  gst_gl_shader_set_uniform_1f (self->shader, "bord", (gfloat) eff_border);

  gst_gl_filter_render_to_target_with_shader (filter, in, out, self->shader);
  return TRUE;
}

static void
gst_gl_wipe_gl_stop (GstGLBaseFilter * base)
{
  GstGLWipe *self = GST_GL_WIPE (base);
  const GstGLFuncs *gl = base->context ? base->context->gl_vtable : NULL;

  if (self->mask_tex && gl) {
    gl->DeleteTextures (1, &self->mask_tex);
    self->mask_tex = 0;
  }
  g_mutex_lock (&self->lock);
  self->tex_serial = 0;
  g_mutex_unlock (&self->lock);
  if (self->shader) {
    gst_object_unref (self->shader);
    self->shader = NULL;
  }

  GST_GL_BASE_FILTER_CLASS (gst_gl_wipe_parent_class)->gl_stop (base);
}

/* ------------------------------------------------------------------ */
/* GObject                                                             */
/* ------------------------------------------------------------------ */

static void
gst_gl_wipe_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstGLWipe *self = GST_GL_WIPE (object);

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_TYPE:{
      gint type = g_value_get_int (value);

      if (!gst_gl_wipe_type_known (type)) {
        GST_WARNING_OBJECT (self, "unknown wipe type %d ignored", type);
      } else if (type != self->type) {
        self->type = type;
        self->serial++;
      }
      break;
    }
    case PROP_BORDER:
      self->border = g_value_get_int (value);
      break;
    case PROP_DEPTH:{
      gint depth = g_value_get_int (value);

      if (depth != self->depth) {
        self->depth = depth;
        self->serial++;
      }
      break;
    }
    case PROP_POSITION:
      self->position = g_value_get_double (value);
      break;
    case PROP_INVERT:{
      gboolean invert = g_value_get_boolean (value);

      if (invert != self->invert) {
        self->invert = invert;
        self->serial++;
      }
      break;
    }
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_wipe_get_property (GObject * object, guint prop_id, GValue * value,
    GParamSpec * pspec)
{
  GstGLWipe *self = GST_GL_WIPE (object);

  g_mutex_lock (&self->lock);
  switch (prop_id) {
    case PROP_TYPE:
      g_value_set_int (value, self->type);
      break;
    case PROP_BORDER:
      g_value_set_int (value, self->border);
      break;
    case PROP_DEPTH:
      g_value_set_int (value, self->depth);
      break;
    case PROP_POSITION:
      g_value_set_double (value, self->position);
      break;
    case PROP_INVERT:
      g_value_set_boolean (value, self->invert);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
  g_mutex_unlock (&self->lock);
}

static void
gst_gl_wipe_finalize (GObject * object)
{
  GstGLWipe *self = GST_GL_WIPE (object);

  if (self->pending_mask)
    gcc_wipemask_destroy (self->pending_mask);
  self->pending_mask = NULL;
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_gl_wipe_parent_class)->finalize (object);
}

static void
gst_gl_wipe_class_init (GstGLWipeClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  gobject_class->set_property = gst_gl_wipe_set_property;
  gobject_class->get_property = gst_gl_wipe_get_property;
  gobject_class->finalize = gst_gl_wipe_finalize;

  g_object_class_install_property (gobject_class, PROP_TYPE,
      g_param_spec_int ("type", "Type",
          "SMPTE transition type (smptealpha's numbering, e.g. 1 = bar-wipe-lr, "
          "201 = clock-cw12)", 1, 1000, DEFAULT_TYPE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_BORDER,
      g_param_spec_int ("border", "Border",
          "The border width of the transition (0 = hard edge)", 0, G_MAXINT,
          DEFAULT_BORDER,
          GST_PARAM_CONTROLLABLE | G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_DEPTH,
      g_param_spec_int ("depth", "Depth", "Depth of the mask in bits", 1,
          MAX_DEPTH, DEFAULT_DEPTH,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_POSITION,
      g_param_spec_double ("position", "Position",
          "Position of the transition effect", 0.0, 1.0, DEFAULT_POSITION,
          GST_PARAM_CONTROLLABLE | G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_INVERT,
      g_param_spec_boolean ("invert", "Invert", "Invert transition mask",
          DEFAULT_INVERT,
          GST_PARAM_CONTROLLABLE | G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  gst_element_class_set_static_metadata (element_class,
      "SMPTE wipe (GPU)", "Filter/Editor/Video",
      "smptealpha on the GPU: SMPTE wipe masks as an alpha channel",
      "GPU Cine Studio");

  GST_GL_BASE_FILTER_CLASS (klass)->gl_stop = gst_gl_wipe_gl_stop;
  GST_GL_FILTER_CLASS (klass)->set_caps = gst_gl_wipe_set_caps;
  GST_GL_FILTER_CLASS (klass)->filter_texture = gst_gl_wipe_filter_texture;

  gst_gl_filter_add_rgba_pad_templates (GST_GL_FILTER_CLASS (klass));
}

static void
gst_gl_wipe_init (GstGLWipe * self)
{
  g_mutex_init (&self->lock);
  self->type = DEFAULT_TYPE;
  self->border = DEFAULT_BORDER;
  self->depth = DEFAULT_DEPTH;
  self->position = DEFAULT_POSITION;
  self->invert = DEFAULT_INVERT;
  self->serial = 1;
}

gboolean
gst_gl_wipe_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gst_gl_wipe_debug, "gccwipe", 0,
      "GPU SMPTE wipe transitions");
  return gst_element_register (NULL, "gccwipe", GST_RANK_NONE,
      GST_TYPE_GL_WIPE);
}
