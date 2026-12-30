/* GPU Cine Studio - shared code of the colour-grade GRAPH elements:
 * gccgradegraph (gstglgradegraph.c, GstGLFilter, GPU) and gcsgradegraph
 * (src/core/cpu/gstcsgradegraph.c, GstVideoFilter on RGBA, CPU).
 *
 * A clip's whole grade (Colour tab) is ONE element with one string property
 * "graph": the grade's nodes and links as compact JSON (ClipEffects::
 * flatten() writes it, LUT paths already absolute):
 *
 *   {"nodes":[{"id":"n1","type":"corrector","enabled":true,"params":{...}},
 *             {"id":"m1","type":"layer","enabled":true,
 *              "params":{"mode":"screen","opacity":0.5}}, ...],
 *    "links":[{"from":"src","to":"n1","port":0}, ...,
 *             {"from":"m1","to":"out","port":0}]}
 *
 * Header-only (static functions), like gstgradecommon.h: both elements parse
 * the graph and build the same evaluation plan here, so they can never
 * disagree on what a graph means. Only the per-op pixel maths is written
 * twice (GLSL in gstglgradegraph.c, C in gstcsgradegraph.c), in the same
 * float operations and order; the blend formulas are documented below.
 *
 * ------------------------------------------------------------------------
 * Semantics
 *  - "src" and "out" are fixed pseudo nodes (the element's input / output).
 *    A node id may not be "src" or "out".
 *  - Node types: corrector, lut3d (one input, port 0), parallel, layer (any
 *    number of input ports 0..GG_MAX_PORTS-1). An unknown type is kept as a
 *    passthrough of its port 0 (forward compatible).
 *  - Splitter / Combiner (Resolve): "splitter" is a passthrough here; for
 *    every link that leaves one of its three outputs (the stored link's
 *    "fromPort" 0 / 1 / 2 = red / green / blue) ClipEffects::
 *    gradeGraphJson () puts a generated one-input node "channel" with the
 *    param "channel" on the way:  y = (x_c, x_c, x_c).  "combiner" has the
 *    input ports 0..2:  y = (in0.r, in1.g, in2.b); an input without a value
 *    is black. A disabled channel node passes the whole picture on, a
 *    disabled combiner its lowest input.
 *  - media: a still picture from a file; no input.  params: location,
 *    fit "fit" | "fill" | "stretch", x, y (% of the frame, from the middle,
 *    y down), scale (100 = as `fit` makes it), opacity 0..100. A disabled one,
 *    or one whose file cannot be read, has no value (a mixer skips it).
 *  - No "links" member (the Colour tab's first, serial format): the nodes
 *    are chained in array order, src -> nodes[0] -> ... -> out.
 *  - One link per input port; an output may feed any number of inputs.
 *  - Invalid graph (unparsable JSON, missing/duplicate/reserved id, a link
 *    to an unknown node, from "out", to "src", a second link into the same
 *    port, port != 0 into a one-input node or "out", a port out of range, a
 *    cycle anywhere): the whole grade passes the frame through unchanged,
 *    and the element logs ONE warning (until a valid graph is set again).
 *  - A value exists for src; for a one-input node iff its port-0 input has
 *    one; for a mixer iff at least one of its inputs has one (inputs without
 *    a value - unconnected ports, branches not fed from src - are skipped).
 *    out = the value of its input, or src when it has none. Only nodes on a
 *    src -> out path are evaluated; "dangling" nodes never run.
 *  - A disabled node is a passthrough of its input (a disabled mixer: of its
 *    lowest-port input that has a value).
 *  - A corrector with neutral params and identity curves, a LUT node whose
 *    file did not load or whose intensity is 0, and a mixer with one input
 *    are passthroughs too (no pass, same picture).
 *  - parallel: equal-weight average of its inputs (Resolve: "equally
 *    combined").  y = sum_i in_i * (1/n), in port order.
 *  - layer: starts with its lowest input, then every further input (higher
 *    port = on top, as in Resolve) is composited over it:
 *        f = blend_mode (b, s)        b = result so far, s = this input
 *        b = b + (f - b) * opacity    (opacity in [0,1])
 *    When one of its inputs has an alpha of its own (a Media node, a Crop or
 *    Rotate on the way: gg_own_alpha ()), all of them are composited with
 *    their alphas (W3C): c = a_s * opacity,  a = a_b + c - a_b c,
 *        y = (c (s + (f - s) a_b) + (1 - c) a_b b) / a
 *  - Alpha of every op's result = alpha of its first input (all branches
 *    come from the same src, so it is the source alpha). No keys/mattes
 *    yet: mixers use full coverage. GgOp.key is reserved for a later
 *    per-node key channel (a slot holding the matte).
 *
 * Blend modes (per channel unless noted; b, s in [0,1]):
 *   normal      s
 *   add         min (b + s, 1)
 *   subtract    max (b - s, 0)
 *   multiply    b * s
 *   screen      1 - (1 - b) * (1 - s)
 *   overlay     b <= 0.5 ? 2 b s : 1 - 2 (1 - b)(1 - s)
 *   hardlight   s <= 0.5 ? 2 b s : 1 - 2 (1 - b)(1 - s)
 *   softlight   (W3C compositing spec)
 *               s <= 0.5 ? b - (1 - 2 s) b (1 - b)
 *                        : b + (2 s - 1)(D(b) - b),
 *               D(b) = b <= 0.25 ? ((16 b - 12) b + 4) b : sqrt (b)
 *   difference  |b - s|
 *   lighten     max (b, s)
 *   darken      min (b, s)
 *   color       SetLum (s, Lum (b))      (non-separable, W3C, with
 *   luminosity  SetLum (b, Lum (s))       Rec.709 luma weights)
 *     Lum (c)       = 0.2126 r + 0.7152 g + 0.0722 b
 *     SetLum (c, l) = ClipColor (c + (l - Lum (c)))
 *     ClipColor (c): l = Lum (c), n = min (r,g,b), x = max (r,g,b)
 *                    if n < 0: c = l + (c - l) * (l / (l - n))
 *                    if x > 1: c = l + (c - l) * ((1 - l) / (x - l))
 *
 * Mid/Detail (corrector param "mid-detail", -100..100, default 0): local
 * contrast, Resolve's "raises the contrast of regions with high edge detail"
 * (definition / clarity; negative softens). It is step 0 of the corrector,
 * on the node's input x, before gstgradecommon.h's steps (the qualifier and
 * the windows still read the untouched input):
 *    B = the blurred luma of the input: box-averaged down to a small grid
 *        whose shorter side is GG_MD_GRID cells whatever the frame size (the
 *        scaled preview, a proxy and the export thus blur the same part of
 *        the picture), gaussian (sigma 2 cells = 1.5% of the shorter side),
 *        read back bilinearly
 *    d = Lum (x) - B ;  d = d / (1 + 4 |d|)       (strong edges get less:
 *                                                  no wide halos)
 *    k = 0.39 * mid-detail / 100   (measured on DaVinci Resolve stills of one
 *        frame at Mid/Detail 0, 100 and -100, 2026-12-24: 0.388 and -0.391;
 *        this shape explains 80% of Resolve's change)
 *    x = clamp (x + k * 4 B (1 - B) * d, 0, 1)    (all three channels:
 *                                                  midtones most, colour
 *                                                  differences kept)
 * Resolve publishes no formula; radius and weights are ours. It
 * costs three passes into grid-sized images (ops MD_DOWN, MD_BLUR_H,
 * MD_BLUR_V, with the same taps on the GPU and the CPU), and only in nodes
 * that use it.
 *
 * Composite mode (corrector param "composite-mode", a blend mode name,
 * default "normal"; Resolve's node menu > Composite Mode): the node's result
 * r is composited over the node's own input x, then the matte mixes it in:
 *    f = blend_mode (x, r) ;  y = x + (f - x) * matte
 * so a node set to e.g. overlay with neutral params is NOT a passthrough. A
 * node LUT belongs to the node: ClipEffects::gradeGraphJson () marks the
 * generated lut3d node with "composite-of": "<corrector id>". When that
 * corrector has a matte or a mode other than normal, it writes its plain
 * result and GG_OP_COMPOSITE does the two steps above after the LUT, so the
 * qualifier / windows limit the LUT too. Without both there is no extra op.
 *
 * Evaluation plan: a list of ops in dependency order. Every op reads up to
 * GG_MAX_IN "slots" and writes a new one (slot 0 = src). A mixer with more
 * inputs is split into several ops (the next op's input 0 is the previous
 * op's result) - identically on GPU and CPU, so both round at the same
 * places. Every intermediate slot is a 16-bit RGBA image (an RGBA16 texture
 * on the GPU, a guint16 buffer on the CPU; values clamped to [0,1] like any
 * unorm framebuffer), so a chain of nodes does not band the way the old
 * one-element-per-node chain (8 bits between nodes) could, and the GPU and
 * CPU twins only differ by float precision, not by rounding ties amplified
 * along the chain. Only the final result is 8-bit (the output frame). A GL
 * context that cannot render to RGBA16 (GLES without EXT_texture_norm16)
 * falls back to RGBA8 intermediates (logged once).
 * ------------------------------------------------------------------------
 */
#ifndef __GST_GRADE_GRAPH_COMMON_H__
#define __GST_GRADE_GRAPH_COMMON_H__

#include <gst/gst.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gstgradecommon.h"
#include "gstlut3dcommon.h"

/* ------------------------------------------------------------------ */
/* Minimal JSON reader (objects, arrays, strings, numbers, literals)   */
/* ------------------------------------------------------------------ */

typedef enum
{
  GJ_NULL, GJ_FALSE, GJ_TRUE, GJ_NUM, GJ_STR, GJ_ARR, GJ_OBJ
} GjKind;

typedef struct _GjVal GjVal;
struct _GjVal
{
  GjKind k;
  gdouble num;
  gchar *str;
  guint n;                      /* items (array) / members (object) */
  GjVal **items;
  gchar **keys;                 /* object member names */
};

typedef struct
{
  const gchar *p;
  gint depth;
} GjParser;

static GjVal *gj_parse_value (GjParser * ps);

G_GNUC_UNUSED static void
gj_free (GjVal * v)
{
  if (!v)
    return;
  for (guint i = 0; i < v->n; i++) {
    gj_free (v->items[i]);
    if (v->keys)
      g_free (v->keys[i]);
  }
  g_free (v->items);
  g_free (v->keys);
  g_free (v->str);
  g_free (v);
}

static void
gj_ws (GjParser * ps)
{
  while (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r')
    ps->p++;
}

static gchar *
gj_parse_string (GjParser * ps)
{
  GString *s;
  if (*ps->p != '"')
    return NULL;
  ps->p++;
  s = g_string_new (NULL);
  while (*ps->p && *ps->p != '"') {
    if (*ps->p == '\\') {
      ps->p++;
      switch (*ps->p) {
        case '"': g_string_append_c (s, '"'); break;
        case '\\': g_string_append_c (s, '\\'); break;
        case '/': g_string_append_c (s, '/'); break;
        case 'b': g_string_append_c (s, '\b'); break;
        case 'f': g_string_append_c (s, '\f'); break;
        case 'n': g_string_append_c (s, '\n'); break;
        case 'r': g_string_append_c (s, '\r'); break;
        case 't': g_string_append_c (s, '\t'); break;
        case 'u': {
          gunichar c = 0;
          for (int i = 1; i <= 4; i++) {
            if (!g_ascii_isxdigit (ps->p[i])) {
              g_string_free (s, TRUE);
              return NULL;
            }
            c = c * 16 + g_ascii_xdigit_value (ps->p[i]);
          }
          ps->p += 4;
          /* surrogate pair */
          if (c >= 0xD800 && c <= 0xDBFF && ps->p[1] == '\\' && ps->p[2] == 'u') {
            gunichar lo = 0;
            gboolean ok = TRUE;
            for (int i = 3; i <= 6; i++) {
              if (!g_ascii_isxdigit (ps->p[i])) {
                ok = FALSE;
                break;
              }
              lo = lo * 16 + g_ascii_xdigit_value (ps->p[i]);
            }
            if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
              c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
              ps->p += 6;
            }
          }
          g_string_append_unichar (s, c);
          break;
        }
        default:
          g_string_free (s, TRUE);
          return NULL;
      }
      ps->p++;
    } else {
      g_string_append_c (s, *ps->p);
      ps->p++;
    }
  }
  if (*ps->p != '"') {
    g_string_free (s, TRUE);
    return NULL;
  }
  ps->p++;
  return g_string_free (s, FALSE);
}

static GjVal *
gj_parse_value (GjParser * ps)
{
  GjVal *v;
  gj_ws (ps);
  if (++ps->depth > 64)
    return NULL;
  v = g_new0 (GjVal, 1);
  switch (*ps->p) {
    case '{':
    case '[':{
      const gboolean obj = *ps->p == '{';
      const gchar close = obj ? '}' : ']';
      GPtrArray *items = g_ptr_array_new ();
      GPtrArray *keys = obj ? g_ptr_array_new () : NULL;
      gboolean ok = TRUE;
      v->k = obj ? GJ_OBJ : GJ_ARR;
      ps->p++;
      gj_ws (ps);
      if (*ps->p == close) {
        ps->p++;
      } else {
        for (;;) {
          GjVal *item;
          if (obj) {
            gchar *key;
            gj_ws (ps);
            key = gj_parse_string (ps);
            if (!key) { ok = FALSE; break; }
            g_ptr_array_add (keys, key);
            gj_ws (ps);
            if (*ps->p != ':') { ok = FALSE; break; }
            ps->p++;
          }
          item = gj_parse_value (ps);
          if (!item) {
            if (obj) {
              g_free (g_ptr_array_index (keys, keys->len - 1));
              g_ptr_array_set_size (keys, keys->len - 1);
            }
            ok = FALSE;
            break;
          }
          g_ptr_array_add (items, item);
          gj_ws (ps);
          if (*ps->p == ',') { ps->p++; continue; }
          if (*ps->p == close) { ps->p++; break; }
          ok = FALSE;
          break;
        }
      }
      v->n = items->len;
      v->items = (GjVal **) g_ptr_array_free (items, FALSE);
      if (keys)
        v->keys = (gchar **) g_ptr_array_free (keys, FALSE);
      if (!ok) {
        gj_free (v);
        v = NULL;
      }
      break;
    }
    case '"':
      v->k = GJ_STR;
      v->str = gj_parse_string (ps);
      if (!v->str) {
        g_free (v);
        v = NULL;
      }
      break;
    case 't':
      if (strncmp (ps->p, "true", 4) == 0) { v->k = GJ_TRUE; ps->p += 4; }
      else { g_free (v); v = NULL; }
      break;
    case 'f':
      if (strncmp (ps->p, "false", 5) == 0) { v->k = GJ_FALSE; ps->p += 5; }
      else { g_free (v); v = NULL; }
      break;
    case 'n':
      if (strncmp (ps->p, "null", 4) == 0) { v->k = GJ_NULL; ps->p += 4; }
      else { g_free (v); v = NULL; }
      break;
    default:{
      gchar *end = NULL;
      if (*ps->p == '-' || g_ascii_isdigit (*ps->p)) {
        v->num = g_ascii_strtod (ps->p, &end);
      }
      if (!end || end == ps->p) {
        g_free (v);
        v = NULL;
      } else {
        v->k = GJ_NUM;
        ps->p = end;
      }
      break;
    }
  }
  ps->depth--;
  return v;
}

/* The parsed document or NULL (syntax error / trailing garbage). */
G_GNUC_UNUSED static GjVal *
gj_parse (const gchar * text)
{
  GjParser ps = { text ? text : "", 0 };
  GjVal *v = gj_parse_value (&ps);
  if (!v)
    return NULL;
  gj_ws (&ps);
  if (*ps.p) {
    gj_free (v);
    return NULL;
  }
  return v;
}

G_GNUC_UNUSED static const GjVal *
gj_get (const GjVal * obj, const gchar * key)
{
  if (!obj || obj->k != GJ_OBJ)
    return NULL;
  for (guint i = 0; i < obj->n; i++)
    if (strcmp (obj->keys[i], key) == 0)
      return obj->items[i];
  return NULL;
}

/* ------------------------------------------------------------------ */
/* Keyframed numbers                                                   */
/* ------------------------------------------------------------------ */
/* Any number of a node's params may be {"kf":[{"t":s,"v":x,"hold":bool},...]}
 * (t = the clip's MEDIA time, as in the clip effects' keyframes): linear
 * between keyframes, "hold" keeps its value up to the next one (Resolve's
 * static keyframe), flat before the first and after the last. The value node
 * of the parsed document becomes a plain GJ_NUM, so everything that reads
 * params sees numbers; gg_graph_at () sets them for a frame's time. */

typedef struct
{
  GjVal *v;                     /* in the document */
  guint n;
  gdouble *t, *val;
  gboolean *hold;
} GjAnim;

/* half a millisecond: a frame's own keyframe counts as reached in spite of
 * the ns rounding of its timestamp */
#define GJ_ANIM_EPS 0.0005

static gdouble
gj_anim_at (const GjAnim * a, gdouble t)
{
  guint i;
  if (t <= a->t[0])
    return a->val[0];
  for (i = a->n - 1; i > 0 && t + GJ_ANIM_EPS < a->t[i]; i--);
  if (i == a->n - 1 || a->hold[i] || t <= a->t[i])
    return a->val[i];
  return a->val[i] + (a->val[i + 1] - a->val[i])
      * ((t - a->t[i]) / (a->t[i + 1] - a->t[i]));
}

static void
gj_anim_clear (gpointer p)
{
  GjAnim *a = p;
  g_free (a->t);
  g_free (a->val);
  g_free (a->hold);
}

/* Turns every keyframed number under `v` into a number (its first value) and
 * appends it to `out`. Malformed or empty lists stay objects: ignored like
 * any value of the wrong type. */
static void
gj_anim_collect (GjVal * v, GArray * out)
{
  const GjVal *kf;
  if (!v)
    return;
  kf = gj_get (v, "kf");
  if (kf && kf->k == GJ_ARR && kf->n > 0) {
    GjAnim a = { v, 0, NULL, NULL, NULL };
    a.t = g_new (gdouble, kf->n);
    a.val = g_new (gdouble, kf->n);
    a.hold = g_new (gboolean, kf->n);
    for (guint i = 0; i < kf->n; i++) {
      const GjVal *t = gj_get (kf->items[i], "t"), *x =
          gj_get (kf->items[i], "v"), *h = gj_get (kf->items[i], "hold");
      guint j;
      if (!t || t->k != GJ_NUM || !x || x->k != GJ_NUM) {
        gj_anim_clear (&a);
        return;
      }
      /* sorted by time; of two at the same time the later entry wins */
      for (j = a.n; j > 0 && a.t[j - 1] > t->num; j--);
      if (j > 0 && a.t[j - 1] == t->num) {
        j--;
      } else {
        for (guint m = a.n; m > j; m--) {
          a.t[m] = a.t[m - 1];
          a.val[m] = a.val[m - 1];
          a.hold[m] = a.hold[m - 1];
        }
        a.n++;
      }
      a.t[j] = t->num;
      a.val[j] = x->num;
      a.hold[j] = h && h->k == GJ_TRUE;
    }
    v->k = GJ_NUM;
    v->num = a.val[0];
    g_array_append_val (out, a);
    return;
  }
  for (guint i = 0; i < v->n; i++)
    gj_anim_collect (v->items[i], out);
}

/* ------------------------------------------------------------------ */
/* Graph model and evaluation plan                                     */
/* ------------------------------------------------------------------ */

/* Inputs per op (= texture inputs of one GPU pass): 1 (input 0, unit 1) +
 * 5 more on units 3..7, with the curve table on unit 0 and the 3D LUT on
 * unit 2 = 8 texture units, the GLES2 minimum. */
#define GG_MAX_IN 6
#define GG_MAX_PORTS 256
#define GG_MAX_NODES 512

#define GG_FROM_SRC (-1)
#define GG_FROM_NONE (-2)

typedef enum
{
  GG_NODE_CORRECTOR, GG_NODE_LUT3D, GG_NODE_PARALLEL, GG_NODE_LAYER,
  GG_NODE_CHANNEL, GG_NODE_COMBINER, GG_NODE_MEDIA,
  GG_NODE_KEYMIX,               /* from "keyMixers"; from[] are key inputs */
  GG_NODE_UNKNOWN
} GgNodeType;

typedef enum
{
  GG_BLEND_NORMAL, GG_BLEND_ADD, GG_BLEND_SUBTRACT, GG_BLEND_MULTIPLY,
  GG_BLEND_SCREEN, GG_BLEND_OVERLAY, GG_BLEND_SOFTLIGHT, GG_BLEND_HARDLIGHT,
  GG_BLEND_DIFFERENCE, GG_BLEND_LIGHTEN, GG_BLEND_DARKEN, GG_BLEND_COLOR,
  GG_BLEND_LUMINOSITY, GG_BLEND_N
} GgBlend;

static const char *const gg_blend_names[GG_BLEND_N] = {
  "normal", "add", "subtract", "multiply", "screen", "overlay", "softlight",
  "hardlight", "difference", "lighten", "darken", "color", "luminosity"
};

/* ------------------------------------------------------------------------
 * Corrector matte (Colour tab Qualifier + Windows, Resolve-like): a
 * corrector node with a matte changes only the selected part of its input,
 *   out = in + (corrected - in) * k,   k = qualifier x windows (absent = 1).
 * Both are computed from the node's INPUT pixel and its position, in the
 * same float operations in C (gg_matte_at) and GLSL (gstglgradegraph.c).
 *
 * Params (corrector "params", all optional, the UI's 0..100 scales):
 *   "qualifier": {"mode":"hsl"|"rgb"|"lum"|"3d", "invert":bool,
 *                 "hue":{"on","center","width","soft","sym"},
 *                 "sat"/"lum"/"red"/"green"/"blue":{"on","low","high","lsoft","hsoft"},
 *                 "finesse":{"blackClip","whiteClip"}}
 *                 "d3":{"kind":"flat"|"soft"|"tight"|"luma","tol","soft",
 *                       "adaptive":bool,"x","y","angle","low","high",
 *                       "lsoft","hsoft","strokes":[{"on","sub",
 *                       "colors":[[r,g,b],...]},...]}
 *     3d: gstgradeq3.h; colours 0..1, at most GCC_Q3_MAX of them.
 *     hue scale: bar % -> degrees = (bar * 3.6 + 280) mod 360.
 *     sym -100..100 (0 = the same on both sides): below 0 the fall-off to the
 *     right (higher bar %) gets steeper, above 0 the one to the left.
 *   "windows": [{"type":"linear"|"circle"|"polygon"|"curve"|"gradient",
 *                "on","invert","size","aspect","pan","tilt","rotate",
 *                "opacity","soft1".."soft4","inside","outside",
 *                "softSides","points":[[x,y],...]}, ...]
 *     the WindowOverlay geometry: centre (pan% of W, (1 - tilt%) of H),
 *     half size H * 0.25 * size/50 times / divided by 2^((aspect-50)/25),
 *     softness in % of H/2: soft1 (circle, gradient); with "softSides": true
 *     a linear window has soft1..4 = top, bottom, left, right and a polygon /
 *     curve "inside" + "outside" (how far the fall-off goes in / out from the
 *     edge); without it soft1 is the softness all around (as before 2026-12-26);
 *     polygon / curve points relative to the window box.
 *   "objectMask": {"layers":[path, ...], "grow", "soft", "invert"}
 *     masks of an object, one per frame (gstobjectmask.h); a later layer
 *     counts before an earlier one. A frame that none of them has a mask for
 *     is not changed by the node at all.
 * The three limit each other (the parts that all of them select).
 * Distances are in picture-height units, so a scaled preview and the full
 * size export select the same part of the picture.
 * Limits (raise freely - the GPU keeps windows in a float texture, one row
 * per window, so only these constants grow): GG_MAX_WINDOWS per node,
 * GG_MAX_WINDOW_POINTS per window after a curve is flattened (10 points
 * per curve segment). More is ignored with a warning.
 * ------------------------------------------------------------------------ */

#include "gstgradeq3.h"
#include "gstobjectmask.h"

#define GG_MAX_WINDOWS 16
#define GG_MAX_WINDOW_POINTS 256
#define GG_WIN_HEAD 4                   /* texels before a window's points */
#define GG_WIN_TEXW (GG_WIN_HEAD + GG_MAX_WINDOW_POINTS / 2)
#define GG_CURVE_STEPS 10

typedef struct
{
  gboolean on;
  gfloat r[4];                  /* hue: centre, width, soft left, right; range: lo, hi,
                                 * lo soft, hi soft (0..100 scale) */
} GgQRow;

typedef struct
{
  /* texel 0: type (0 linear, 1 circle, 2 polygon/curve, 4 gradient),
   * invert, opacity 0..1, soft; texel 1: centre x (fraction of W), centre y
   * (fraction of H), half w, half h; texel 2: cos, sin, n points, 0;
   * texel 3: linear: soft top, bottom, left, right; polygon / curve: the
   * softness inside the edge (texel 0's is outside);
   * then the points, two per texel, in height units in the window frame */
  gfloat t[GG_WIN_TEXW * 4];
} GgWin;

typedef struct
{
  gint n;
  gchar **path;
  GccObjFile **file;            /* opened by the rendering thread; NULL: not there (yet) */
  gdouble grow, soft;
  gboolean invert;
  GccObjField *field;           /* of the frame being made, NULL: it has no mask */
  gfloat m[4];                  /* the node's input is turned (gg_fx_turn ()) */
} GgObj;

typedef struct
{
  gint qual;                    /* 0 none, 1 hsl (also "lum"), 2 rgb, 3 3d */
  gboolean invert;
  GgQRow row[3];                /* hsl: hue, sat, lum; rgb: red, green, blue */
  gfloat clip_lo, clip_k;       /* finesse black clip, 1 / (white - black) */
  gint n_win;
  GgWin *win;
  gint win_row;                 /* GPU: first row in the window texture; the 3d
                                 * qualifier's samples are the row after them */
  GccQ3 q3;
  GgObj *obj;                   /* NULL: no object mask */
} GgMatte;

G_GNUC_UNUSED static gboolean
gg_matte_active (const GgMatte * m)
{
  return m->qual > 0 || m->n_win > 0 || m->obj != NULL;
}

static void
gg_obj_free (GgObj * o)
{
  if (!o)
    return;
  for (gint i = 0; i < o->n; i++) {
    g_free (o->path[i]);
    gcc_obj_file_unref (o->file[i]);
  }
  g_free (o->path);
  g_free (o->file);
  gcc_obj_field_unref (o->field);
  g_free (o);
}

/* The object mask in one point of the picture */
static inline gfloat
gg_obj_value (const GgObj * o, gfloat u, gfloat v)
{
  gfloat k;
  if (!o->field)
    return 0.0f;
  u -= 0.5f;
  v -= 0.5f;
  k = gcc_obj_field_at (o->field, o->m[0] * u + o->m[1] * v + 0.5f,
      o->m[2] * u + o->m[3] * v + 0.5f);
  return o->invert ? 1.0f - k : k;
}

static gdouble
gg_num (const GjVal * o, const gchar * key, gdouble def)
{
  const GjVal *v = gj_get (o, key);
  return v && v->k == GJ_NUM ? v->num : def;
}

/* A softness (% of half the picture height) in picture heights */
static gdouble
gg_soft (const GjVal * o, const gchar * key)
{
  return MAX (0.0, gg_num (o, key, 0)) / 100.0 * 0.5;
}

static gboolean
gg_bool (const GjVal * o, const gchar * key)
{
  const GjVal *v = gj_get (o, key);
  return v && v->k == GJ_TRUE;
}

static void
gg_qrow (GgQRow * r, const GjVal * o, gboolean hue)
{
  r->on = o && o->k == GJ_OBJ && gg_bool (o, "on");
  if (hue) {
    r->r[0] = (gfloat) gg_num (o, "center", 0);
    r->r[1] = (gfloat) gg_num (o, "width", 0);
    const gdouble soft = gg_num (o, "soft", 0);
    const gdouble sym = CLAMP (gg_num (o, "sym", 0), -100.0, 100.0) / 100.0;
    r->r[2] = (gfloat) (soft * (sym > 0.0 ? 1.0 - sym : 1.0));
    r->r[3] = (gfloat) (soft * (sym < 0.0 ? 1.0 + sym : 1.0));
  } else {
    r->r[0] = (gfloat) gg_num (o, "low", 0);
    r->r[1] = (gfloat) gg_num (o, "high", 100);
    r->r[2] = (gfloat) gg_num (o, "lsoft", 0);
    r->r[3] = (gfloat) gg_num (o, "hsoft", 0);
  }
}

/* -> the qualifier selects something */
static gboolean
gg_q3_parse (GccQ3 * o, const GjVal * d, const gchar * node_id,
    GPtrArray * warn)
{
  const GjVal *kv = gj_get (d, "kind"), *st = gj_get (d, "strokes");
  const GjVal *av = gj_get (d, "adaptive");
  const gchar *ks = kv && kv->k == GJ_STR ? kv->str : "flat";
  const gboolean adaptive = !av || av->k == GJ_TRUE;
  gboolean full = FALSE;

  gcc_q3_begin (o, strcmp (ks, "soft") == 0 ? 1 : strcmp (ks, "tight") == 0 ? 2
      : strcmp (ks, "luma") == 0 ? 3 : 0, gg_num (d, "tol", 20),
      gg_num (d, "low", 20), gg_num (d, "high", 20), gg_num (d, "lsoft", 20),
      gg_num (d, "hsoft", 20));
  for (guint i = 0; st && st->k == GJ_ARR && i < st->n; i++) {
    const GjVal *s = st->items[i], *on = gj_get (s, "on");
    const GjVal *cs = gj_get (s, "colors");
    if (on && on->k == GJ_FALSE)
      continue;
    for (guint j = 0; cs && cs->k == GJ_ARR && j < cs->n; j++) {
      const GjVal *c = cs->items[j];
      gdouble rgb[3];
      if (c->k != GJ_ARR || c->n < 3 || c->items[0]->k != GJ_NUM
          || c->items[1]->k != GJ_NUM || c->items[2]->k != GJ_NUM)
        continue;
      for (gint k = 0; k < 3; k++)
        rgb[k] = c->items[k]->num;
      if (!gcc_q3_add (o, rgb, gg_bool (s, "sub"), gg_num (d, "soft", 20),
              adaptive, gg_num (d, "x", 0), gg_num (d, "y", 0), gg_num (d,
                  "angle", 0)))
        full = TRUE;
    }
  }
  if (full)
    g_ptr_array_add (warn, g_strdup_printf ("node %s: more than %d colours in "
            "the 3D qualifier, the rest is ignored", node_id, GCC_Q3_MAX));
  return o->added > 0;
}

/* Parses a corrector's qualifier / windows; warnings go to `warn`. */
static void
gg_matte_parse (GgMatte * m, const GjVal * params, const gchar * node_id,
    GPtrArray * warn)
{
  const GjVal *q = gj_get (params, "qualifier");
  const GjVal *ws = gj_get (params, "windows");

  memset (m, 0, sizeof (*m));
  if (q && q->k == GJ_OBJ) {
    const GjVal *mode = gj_get (q, "mode");
    const gchar *ms = mode && mode->k == GJ_STR ? mode->str : "hsl";
    const GjVal *f = gj_get (q, "finesse");
    gdouble lo, hi;
    if (strcmp (ms, "rgb") == 0) {
      m->qual = 2;
      gg_qrow (&m->row[0], gj_get (q, "red"), FALSE);
      gg_qrow (&m->row[1], gj_get (q, "green"), FALSE);
      gg_qrow (&m->row[2], gj_get (q, "blue"), FALSE);
    } else if (strcmp (ms, "lum") == 0) {
      m->qual = 1;
      gg_qrow (&m->row[2], gj_get (q, "lum"), FALSE);
    } else if (strcmp (ms, "hsl") == 0) {
      m->qual = 1;
      gg_qrow (&m->row[0], gj_get (q, "hue"), TRUE);
      gg_qrow (&m->row[1], gj_get (q, "sat"), FALSE);
      gg_qrow (&m->row[2], gj_get (q, "lum"), FALSE);
    } else if (strcmp (ms, "3d") == 0) {
      m->qual = gg_q3_parse (&m->q3, gj_get (q, "d3"), node_id, warn) ? 3 : 0;
    } else {
      g_ptr_array_add (warn, g_strdup_printf ("node %s: qualifier mode '%s' "
              "is not supported yet, ignored", node_id, ms));
    }
    if (m->qual != 3 && !m->row[0].on && !m->row[1].on && !m->row[2].on)
      m->qual = 0;
    m->invert = gg_bool (q, "invert");
    lo = gg_num (f, "blackClip", 0) / 100.0;
    hi = MAX (lo + 1e-3, gg_num (f, "whiteClip", 100) / 100.0);
    m->clip_lo = (gfloat) lo;
    m->clip_k = (gfloat) (1.0 / (hi - lo));
  }
  {
    const GjVal *o = gj_get (params, "objectMask");
    const GjVal *l = o && o->k == GJ_OBJ ? gj_get (o, "layers") : NULL;
    if (l && l->k == GJ_ARR) {    /* (none: an object without a mask, the node does nothing) */
      m->obj = g_new0 (GgObj, 1);
      m->obj->path = g_new0 (gchar *, l->n + 1);
      m->obj->file = g_new0 (GccObjFile *, l->n + 1);
      for (guint i = 0; i < l->n; i++)
        if (l->items[i]->k == GJ_STR)
          m->obj->path[m->obj->n++] = g_strdup (l->items[i]->str);
      m->obj->grow = CLAMP (gg_num (o, "grow", 0), -200, 200);
      m->obj->soft = CLAMP (gg_num (o, "soft", 0), 0, 100);
      m->obj->invert = gg_bool (o, "invert");
    }
  }
  if (ws && ws->k == GJ_ARR) {
    m->win = g_new0 (GgWin, MAX (ws->n, 1));
    for (guint i = 0; i < ws->n; i++) {
      const GjVal *w = ws->items[i];
      const GjVal *tv = gj_get (w, "type"), *pv = gj_get (w, "points"), *tr;
      const gchar *ts = tv && tv->k == GJ_STR ? tv->str : "linear";
      GgWin *o;
      gint type, np = 0;
      gdouble a, hs, hw, hh, rot;
      if (!w || w->k != GJ_OBJ || !gg_bool (w, "on"))
        continue;
      if (m->n_win >= GG_MAX_WINDOWS) {
        g_ptr_array_add (warn, g_strdup_printf ("node %s: more than %d "
                "windows, the rest is ignored", node_id, GG_MAX_WINDOWS));
        break;
      }
      type = strcmp (ts, "circle") == 0 ? 1 : strcmp (ts, "polygon") == 0 ? 2
          : strcmp (ts, "curve") == 0 ? 3 : strcmp (ts, "gradient") == 0 ? 4
          : 0;
      o = &m->win[m->n_win];
      tr = gj_get (w, "track");
      a = pow (2.0, (gg_num (w, "aspect", 50) - 50.0) / 25.0);
      hs = 0.25 * gg_num (w, "size", 50) / 50.0 * gg_num (tr, "s", 1);
      hw = hs * a;
      hh = hs / a;
      rot = (gg_num (w, "rotate", 0) + gg_num (tr, "r", 0)) * G_PI / 180.0;
      if (type == 2 || type == 3) {
        gdouble raw[GG_MAX_WINDOW_POINTS][2];
        gint nr = 0;
        for (guint j = 0; pv && pv->k == GJ_ARR && j < pv->n; j++) {
          const GjVal *p = pv->items[j];
          if (p->k != GJ_ARR || p->n < 2 || p->items[0]->k != GJ_NUM
              || p->items[1]->k != GJ_NUM)
            continue;
          if (nr >= GG_MAX_WINDOW_POINTS) {
            nr = GG_MAX_WINDOW_POINTS + 1;
            break;
          }
          raw[nr][0] = p->items[0]->num;
          raw[nr][1] = p->items[1]->num;
          nr++;
        }
        if (nr > GG_MAX_WINDOW_POINTS || (type == 3
                && nr * GG_CURVE_STEPS > GG_MAX_WINDOW_POINTS)) {
          g_ptr_array_add (warn, g_strdup_printf ("node %s: window %u has "
                  "too many points (at most %d, a curve %d), ignored",
                  node_id, i, GG_MAX_WINDOW_POINTS,
                  GG_MAX_WINDOW_POINTS / GG_CURVE_STEPS));
          continue;
        }
        if (type == 3 && nr >= 3) {
          /* the overlay's closed Catmull-Rom curve as a polyline */
          for (gint j = 0; j < nr; j++) {
            const gdouble *p0 = raw[(j - 1 + nr) % nr], *p1 = raw[j],
                *p2 = raw[(j + 1) % nr], *p3 = raw[(j + 2) % nr];
            gdouble c1x = p1[0] + (p2[0] - p0[0]) / 6.0;
            gdouble c1y = p1[1] + (p2[1] - p0[1]) / 6.0;
            gdouble c2x = p2[0] - (p3[0] - p1[0]) / 6.0;
            gdouble c2y = p2[1] - (p3[1] - p1[1]) / 6.0;
            for (gint s = 0; s < GG_CURVE_STEPS; s++) {
              gdouble t = s / (gdouble) GG_CURVE_STEPS, u = 1.0 - t;
              gdouble x = u * u * u * p1[0] + 3 * u * u * t * c1x
                  + 3 * u * t * t * c2x + t * t * t * p2[0];
              gdouble y = u * u * u * p1[1] + 3 * u * u * t * c1y
                  + 3 * u * t * t * c2y + t * t * t * p2[1];
              o->t[GG_WIN_HEAD * 4 + np * 2] = (gfloat) (x * 2.0 * hw);
              o->t[GG_WIN_HEAD * 4 + np * 2 + 1] = (gfloat) (y * 2.0 * hh);
              np++;
            }
          }
        } else {
          for (gint j = 0; j < nr; j++) {
            o->t[GG_WIN_HEAD * 4 + np * 2] = (gfloat) (raw[j][0] * 2.0 * hw);
            o->t[GG_WIN_HEAD * 4 + np * 2 + 1] =
                (gfloat) (raw[j][1] * 2.0 * hh);
            np++;
          }
        }
        type = 2;
      }
      o->t[0] = (gfloat) type;
      o->t[1] = gg_bool (w, "invert") ? 1.0f : 0.0f;
      o->t[2] = (gfloat) CLAMP (gg_num (w, "opacity", 100) / 100.0, 0.0, 1.0);
      {
        const gboolean own = gg_bool (w, "softSides");
        const gdouble s1 = gg_soft (w, "soft1");
        o->t[3] = (gfloat) s1;
        for (gint j = 0; j < 4; j++)
          o->t[12 + j] = 0.0f;
        if (type == 0) {
          static const gchar *side[4] = { "soft1", "soft2", "soft3", "soft4" };
          for (gint j = 0; j < 4; j++)
            o->t[12 + j] = (gfloat) (own ? gg_soft (w, side[j]) : s1);
        } else if (type == 2 && own) {
          o->t[3] = (gfloat) gg_soft (w, "outside");
          o->t[12] = (gfloat) gg_soft (w, "inside");
        }
      }
      o->t[4] = (gfloat) ((gg_num (w, "pan", 50) + gg_num (tr, "x", 0))
          / 100.0);
      o->t[5] = (gfloat) (1.0 - (gg_num (w, "tilt", 50) + gg_num (tr, "y",
                  0)) / 100.0);
      o->t[6] = (gfloat) hw;
      o->t[7] = (gfloat) hh;
      o->t[8] = (gfloat) cos (rot);
      o->t[9] = (gfloat) sin (rot);
      o->t[10] = (gfloat) np;
      m->n_win++;
    }
  }
}

static gfloat
gg_mrange (const gfloat * r, gfloat v)
{
  if (v >= r[0] && v <= r[1])
    return 1.0f;
  if (v < r[0])
    return r[2] > 0.0f ? MAX (0.0f, 1.0f - (r[0] - v) / r[2]) : 0.0f;
  return r[3] > 0.0f ? MAX (0.0f, 1.0f - (v - r[1]) / r[3]) : 0.0f;
}

static gfloat
gg_mhue (const gfloat * r, gfloat h)
{
  gfloat d, hw, e, s;
  if (r[1] >= 100.0f)
    return 1.0f;
  e = h - r[0];
  e = e > 50.0f ? e - 100.0f : (e < -50.0f ? e + 100.0f : e);
  d = fabsf (e);
  s = e < 0.0f ? r[2] : r[3];
  hw = r[1] * 0.5f;
  if (d <= hw)
    return 1.0f;
  return s > 0.0f ? MAX (0.0f, 1.0f - (d - hw) / s) : 0.0f;
}

/* GLSL mod() */
static inline gfloat
gg_mod (gfloat x, gfloat y)
{
  return x - y * floorf (x / y);
}

static gfloat
gg_mqual (const GgMatte * m, const gfloat * c)
{
  gfloat w = 1.0f;
  if (m->qual == 3)
    return gcc_q3_at (&m->q3, c);
  if (m->qual == 1) {
    gfloat mx = MAX (MAX (c[0], c[1]), c[2]), mn = MIN (MIN (c[0], c[1]), c[2]);
    gfloat ch = mx - mn, hd = 0.0f, h, L, s, l;
    if (ch > 1e-9f) {
      if (mx == c[0])
        hd = 60.0f * gg_mod ((c[1] - c[2]) / ch + 6.0f, 6.0f);
      else if (mx == c[1])
        hd = 60.0f * ((c[2] - c[0]) / ch + 2.0f);
      else
        hd = 60.0f * ((c[0] - c[1]) / ch + 4.0f);
    }
    h = gg_mod (hd - 280.0f + 720.0f, 360.0f) / 3.6f;
    L = (mx + mn) * 0.5f;
    s = ch < 1e-9f ? 0.0f : 100.0f * MIN (1.0f,
        ch / (1.0f - fabsf (2.0f * L - 1.0f) + 1e-9f));
    l = 100.0f * CLAMP (0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2],
        0.0f, 1.0f);
    if (m->row[0].on)
      w *= gg_mhue (m->row[0].r, h);
    if (m->row[1].on)
      w *= gg_mrange (m->row[1].r, s);
    if (m->row[2].on)
      w *= gg_mrange (m->row[2].r, l);
  } else if (m->qual == 2) {
    for (int i = 0; i < 3; i++)
      if (m->row[i].on)
        w *= gg_mrange (m->row[i].r, c[i] * 100.0f);
  }
  return w;
}

static gfloat
gg_mseg (gfloat px, gfloat py, gfloat x1, gfloat y1, gfloat x2, gfloat y2)
{
  gfloat dx = x2 - x1, dy = y2 - y1, L = dx * dx + dy * dy;
  gfloat t = L > 0.0f ? CLAMP (((px - x1) * dx + (py - y1) * dy) / L, 0.0f,
      1.0f) : 0.0f;
  gfloat ex = px - (x1 + t * dx), ey = py - (y1 + t * dy);
  return sqrtf (ex * ex + ey * ey);
}

/* (u, v): pixel centre as a fraction of the picture, v = 0 at the top;
 * ar = width / height */
static gfloat
gg_mwin (const GgWin * o, gfloat u, gfloat v, gfloat ar)
{
  const gfloat *t = o->t;
  gfloat dx = (u - t[4]) * ar, dy = v - t[5];
  gfloat lx = dx * t[8] - dy * t[9], ly = dx * t[9] + dy * t[8];
  gfloat soft = t[3], w, d;
  if (t[0] > 3.5f) {
    w = soft > 1e-6f ? CLAMP (0.5f - ly / (2.0f * soft), 0.0f, 1.0f)
        : (ly <= 0.0f ? 1.0f : 0.0f);
  } else {
    if (t[0] < 0.5f) {
      gfloat ax = MAX (fabsf (lx) - t[6], 0.0f), ay = MAX (fabsf (ly) - t[7],
          0.0f);
      const gfloat sx = lx < 0.0f ? t[14] : t[15], sy = ly < 0.0f ? t[12] : t[13];
      ax = ax > 0.0f ? (sx > 1e-6f ? ax / sx : 1.0f) : 0.0f;
      ay = ay > 0.0f ? (sy > 1e-6f ? ay / sy : 1.0f) : 0.0f;
      d = sqrtf (ax * ax + ay * ay);
      soft = 1.0f;
    } else if (t[0] < 1.5f) {
      gfloat qx = lx / MAX (t[6], 1e-6f), qy = ly / MAX (t[7], 1e-6f);
      d = MAX (0.0f, (sqrtf (qx * qx + qy * qy) - 1.0f) * sqrtf (t[6] * t[7]));
    } else {
      gint n = (gint) (t[10] + 0.5f);
      gboolean inside = FALSE;
      gfloat md = 1e30f;
      const gfloat *P = t + GG_WIN_HEAD * 4;
      if (n < 3)
        return 0.0f;
      for (gint i = 0, j = n - 1; i < n; j = i++) {
        gfloat xi = P[i * 2], yi = P[i * 2 + 1], xj = P[j * 2], yj = P[j * 2 + 1];
        if ((yi > ly) != (yj > ly)
            && lx < (xj - xi) * (ly - yi) / (yj - yi) + xi)
          inside = !inside;
        md = MIN (md, gg_mseg (lx, ly, xi, yi, xj, yj));
      }
      d = (inside ? -md : md) + t[12];
      soft = soft + t[12];
    }
    w = d <= 0.0f ? 1.0f : (soft > 1e-6f ? MAX (0.0f, 1.0f - d / soft) : 0.0f);
  }
  if (t[1] > 0.5f)
    w = 1.0f - w;
  return w * t[2];
}

G_GNUC_UNUSED static gfloat
gg_matte_at (const GgMatte * m, const gfloat * c, gfloat u, gfloat v,
    gfloat ar)
{
  gfloat k = 1.0f;
  if (m->qual > 0) {
    gfloat q = CLAMP ((gg_mqual (m, c) - m->clip_lo) * m->clip_k, 0.0f, 1.0f);
    k = m->invert ? 1.0f - q : q;
  }
  if (m->n_win > 0) {
    gfloat o = 1.0f;
    for (gint i = 0; i < m->n_win; i++)
      o *= 1.0f - gg_mwin (&m->win[i], u, v, ar);
    k *= 1.0f - o;
  }
  if (m->obj)
    k *= gg_obj_value (m->obj, u, v);
  return k;
}

#include "gstgradekeycommon.h"
#include "gstgradefxcommon.h"
#include "gstgradepicture.h"

/* --- Mid/Detail (documented at the top) --- */
#define GG_MD_GRID 135          /* cells along the shorter side */
#define GG_MD_TAPS 8            /* per cell and direction, for the average */
#define GG_MD_RADIUS 6          /* gaussian taps on each side */
#define GG_MD_SIGMA 2.0         /* cells */

G_GNUC_UNUSED static void
gg_md_grid (gint w, gint h, gint * gw, gint * gh)
{
  const gint side = MIN (w, h), n = MAX (1, MIN (GG_MD_GRID, side));
  *gw = MAX (1, (gint) (((gint64) w * n + side / 2) / MAX (side, 1)));
  *gh = MAX (1, (gint) (((gint64) h * n + side / 2) / MAX (side, 1)));
}

/* centre weight and the weights at 1..GG_MD_RADIUS cells, sum 1 */
G_GNUC_UNUSED static void
gg_md_weights (gfloat w[GG_MD_RADIUS + 1])
{
  gdouble v[GG_MD_RADIUS + 1], sum = 0.0;
  for (gint i = 0; i <= GG_MD_RADIUS; i++) {
    v[i] = exp (-(gdouble) (i * i) / (2.0 * GG_MD_SIGMA * GG_MD_SIGMA));
    sum += i ? 2.0 * v[i] : v[i];
  }
  for (gint i = 0; i <= GG_MD_RADIUS; i++)
    w[i] = (gfloat) (v[i] / sum);
}

/* GLSL twin: gg_middetail () */
G_GNUC_UNUSED static inline void
gg_md_apply (gfloat k, gfloat b, const gfloat * in, gfloat * out)
{
  gfloat d = 0.2126f * in[0] + 0.7152f * in[1] + 0.0722f * in[2] - b;
  d = d / (1.0f + 4.0f * fabsf (d));
  d = k * (4.0f * b * (1.0f - b)) * d;
  for (int c = 0; c < 3; c++) {
    const gfloat v = in[c] + d;
    out[c] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
  }
}

typedef struct
{
  gchar *id;
  GgNodeType type;
  gboolean enabled;
  gint n_ports;                 /* input ports with a link (max port + 1) */
  gint *from;                   /* per port: node index, GG_FROM_SRC/NONE */

  /* corrector */
  GgFx *fx;                     /* its effects, before everything else */
  gint n_fx;
  gfloat md;                    /* Mid/Detail strength, 0 = off */
  GccGradeConsts k;
  gboolean use_curves;
  guint8 curve_table[GCC_GRADE_TABLE_BYTES];
  gfloat *chan;                 /* CPU only, lazily: steps 1-6 for every
                                 * 16-bit input value, 3 x 65536 floats */
  gfloat *ref;                  /* CPU only, lazily: lum-mix reference
                                 * (gcc_grade_ref), 65536 floats */
  gint curve_row;               /* row in the GPU curve texture, -1 = none */

  /* lut3d */
  GccLut3D *lut;                /* NULL = no usable LUT */
  gfloat intensity;

  gint composite_of;            /* the corrector this LUT belongs to, or -1 */

  gint channel;                 /* channel: 0..2 */

  GccPicture *pic;              /* media: NULL = no value */
  gint fit;                     /* 0 fit, 1 fill, 2 stretch */
  gfloat place[4];              /* x, y, scale, opacity as in the params */

  /* layer; corrector: composite mode over its own input */
  GgBlend mode;
  gfloat opacity;

  /* corrector: qualifier / windows (see GgMatte) */
  GgMatte matte;
  gboolean deferred;            /* mode and matte are applied after its LUT */
  GgKey key;
  gint key_from;                /* node its key input comes from, or -1 */
  gboolean key_wanted;          /* probed: its key is made in any case */
  gint img_slot, key_slot;      /* its input picture / key, -1 = none */

  gint *codes;                  /* keymix: GG_KM_* per port */
} GgNode;

typedef enum
{
  GG_OP_CORRECTOR, GG_OP_LUT3D, GG_OP_SUM, GG_OP_LAYER,
  /* channel: w[0] = the channel; combiner: w[0] = 3, w[1..3] = 1 for an
   * input with a value, else 0 */
  GG_OP_CHANNELS,
  GG_OP_COMPOSITE,              /* in[0] = the node's input, in[1] = result */
  /* keys: one channel (GPU: r = g = b) */
  GG_OP_KEY,                    /* in[0] = the node's input, in[1] = key input */
  GG_OP_KEYMIX,                 /* w[] = codes; in[0] after the first op: the
                                 * mix so far (code -1) */
  GG_OP_MEDIA,                  /* in[0] is only drawn over */
  GG_OP_FX,                     /* w[0] = the index of the node's effect */
  /* Mid/Detail: these write grid-sized images (gg_md_grid ()) */
  GG_OP_MD_DOWN, GG_OP_MD_BLUR_H, GG_OP_MD_BLUR_V
} GgOpKind;

typedef struct
{
  GgOpKind kind;
  gint node;                    /* the node this op belongs to */
  gint n_in;
  gint in[GG_MAX_IN];           /* slots read */
  gfloat w[GG_MAX_IN];          /* GG_OP_SUM weights */
  gint out;                     /* slot written */
  gint key;                     /* corrector, composite: the node's key slot,
                                 * -1 = its matte is computed in the op */
} GgOp;

typedef struct _GgGraph
{
  gint refcount;
  gboolean valid;
  gchar *error;                 /* why the graph is invalid */
  GPtrArray *warnings;          /* non-fatal (a LUT that did not load) */

  GgNode *nodes;
  gint n_nodes;
  gint alpha_from;              /* whose key is the output's alpha, or -1 */
  gint out_from;                /* node index, GG_FROM_SRC or GG_FROM_NONE */
  gint cut_from;                /* "cut": whose key cuts a part out, or -1 */

  GgOp *ops;
  gint n_ops;
  gint n_slots;                 /* slot 0 = src */
  gint final_slot;
  gint cut_slot;                /* the result with alpha times that key: a
                                 * second picture (cpu/gstcut.h); -1 = none */
  gint *last_use;               /* per slot: last op reading it, n_ops =
                                 * the final result, -1 = never read */
  gint n_curve_rows;
  gint n_win_rows;              /* windows of all corrector mattes (GPU rows) */
  gint *node_slot;              /* per node: the slot holding its output when
                                 * it is on the evaluated path, else -1 */

  /* keyframed graph (gg_graph_at ()); anim = NULL: the same on every frame */
  GArray *anim;                 /* GjAnim, into doc */
  GjVal *doc;
  gchar *probe;
  struct _GgGraph *cur;         /* the graph of the last frame's values */
} GgGraph;

G_GNUC_UNUSED static GgGraph *
gg_graph_ref (GgGraph * g)
{
  if (g)
    g_atomic_int_inc (&g->refcount);
  return g;
}

G_GNUC_UNUSED static void
gg_graph_unref (GgGraph * g)
{
  if (!g || !g_atomic_int_dec_and_test (&g->refcount))
    return;
  for (gint i = 0; i < g->n_nodes; i++) {
    g_free (g->nodes[i].id);
    g_free (g->nodes[i].from);
    g_free (g->nodes[i].chan);
    g_free (g->nodes[i].ref);
    gcc_lut3d_unref (g->nodes[i].lut);
    gcc_picture_unref (g->nodes[i].pic);
    g_free (g->nodes[i].matte.win);
    gg_obj_free (g->nodes[i].matte.obj);
    g_free (g->nodes[i].codes);
    g_free (g->nodes[i].fx);
  }
  g_free (g->nodes);
  g_free (g->ops);
  g_free (g->last_use);
  g_free (g->node_slot);
  g_free (g->error);
  if (g->warnings)
    g_ptr_array_unref (g->warnings);
  if (g->anim)
    g_array_unref (g->anim);
  gj_free (g->doc);
  g_free (g->probe);
  gg_graph_unref (g->cur);
  g_free (g);
}

static gboolean
gg_is_mixer (GgNodeType t)
{
  return t == GG_NODE_PARALLEL || t == GG_NODE_LAYER || t == GG_NODE_COMBINER;
}

static gint
gg_find_node (const GgGraph * g, const gchar * id)
{
  for (gint i = 0; i < g->n_nodes; i++)
    if (strcmp (g->nodes[i].id, id) == 0)
      return i;
  return -1;
}

static void
gg_set_input (GgNode * n, gint port, gint from)
{
  if (port >= n->n_ports) {
    n->from = g_renew (gint, n->from, port + 1);
    for (gint p = n->n_ports; p <= port; p++)
      n->from[p] = GG_FROM_NONE;
    n->n_ports = port + 1;
  }
  n->from[port] = from;
}

static GgBlend
gg_parse_blend (GgGraph * g, const GgNode * n, const GjVal * m)
{
  if (!m || m->k != GJ_STR)
    return GG_BLEND_NORMAL;
  for (int i = 0; i < GG_BLEND_N; i++)
    if (strcmp (m->str, gg_blend_names[i]) == 0)
      return (GgBlend) i;
  g_ptr_array_add (g->warnings, g_strdup_printf ("node %s: unknown "
          "layer mode '%s', using normal", n->id, m->str));
  return GG_BLEND_NORMAL;
}

static void
gg_node_params (GgGraph * g, GgNode * n, const GjVal * params)
{
  switch (n->type) {
    case GG_NODE_CORRECTOR:{
      GccGradeParams p;
      gcc_grade_params_init (&p);
      for (guint i = 0; params && params->k == GJ_OBJ && i < params->n; i++) {
        const GjVal *v = params->items[i];
        if (strcmp (params->keys[i], "curve-points") == 0) {
          if (v->k == GJ_STR) {
            g_free (p.curve_points);
            p.curve_points = g_strdup (v->str);
          }
        } else if (strcmp (params->keys[i], "mid-detail") == 0) {
          if (v->k == GJ_NUM && v->num >= -100.0 && v->num <= 100.0)
            n->md = (gfloat) (v->num / 100.0 * 0.39);
        } else if (v->k == GJ_NUM) {
          gcc_grade_set_double_by_name (&p, params->keys[i], v->num);
        }
      }
      n->mode = gg_parse_blend (g, n, gj_get (params, "composite-mode"));
      gg_matte_parse (&n->matte, params, n->id, g->warnings);
      gg_key_parse (&n->key, params);
      n->n_fx = gg_fx_parse (gj_get (params, "fx"), n->id, g->warnings,
          &n->fx);
      n->matte.win_row = g->n_win_rows;
      g->n_win_rows += n->matte.n_win + (n->matte.qual == 3 ? 1 : 0);
      n->use_curves =
          !gcc_grade_build_curve_table (&p, n->curve_table);
      gcc_grade_derive (&p, n->curve_table, &n->k);
      gcc_grade_params_clear (&p);
      break;
    }
    case GG_NODE_LUT3D:{
      const GjVal *f = gj_get (params, "lut-file");
      const GjVal *in = gj_get (params, "intensity");
      const GjVal *of = gj_get (params, "composite-of");
      if (of && of->k == GJ_STR) {
        const gint c = gg_find_node (g, of->str);
        if (c >= 0 && g->nodes[c].type == GG_NODE_CORRECTOR
            && n->n_ports == 1 && n->from[0] == c) {
          n->composite_of = c;
          g->nodes[c].deferred = TRUE;
        }
      }
      n->intensity = 1.0f;
      /* gcclut3d's range: an out-of-range value is rejected (default 1) */
      if (in && in->k == GJ_NUM && in->num >= 0.0 && in->num <= 1.0)
        n->intensity = (gfloat) in->num;
      if (f && f->k == GJ_STR && f->str[0]) {
        GError *err = NULL;
        n->lut = gcc_lut3d_get (f->str, &err);
        if (!n->lut) {
          g_ptr_array_add (g->warnings, g_strdup_printf ("node %s: %s", n->id,
                  err ? err->message : "LUT not loaded"));
          g_clear_error (&err);
        }
      }
      break;
    }
    case GG_NODE_LAYER:{
      const GjVal *o = gj_get (params, "opacity");
      n->mode = gg_parse_blend (g, n, gj_get (params, "mode"));
      n->opacity = 1.0f;
      if (o && o->k == GJ_NUM)
        n->opacity = (gfloat) CLAMP (o->num, 0.0, 1.0);
      break;
    }
    case GG_NODE_CHANNEL:
      n->channel = CLAMP ((gint) gg_num (params, "channel", 0), 0, 2);
      break;
    case GG_NODE_MEDIA:{
      const GjVal *f = gj_get (params, "location"), *m = gj_get (params, "fit");
      GError *err = NULL;
      n->fit = m && m->k == GJ_STR ? strcmp (m->str, "fill") == 0 ? 1
          : strcmp (m->str, "stretch") == 0 ? 2 : 0 : 0;
      n->place[0] = (gfloat) CLAMP (gg_num (params, "x", 0), -200.0, 200.0);
      n->place[1] = (gfloat) CLAMP (gg_num (params, "y", 0), -200.0, 200.0);
      n->place[2] = (gfloat) CLAMP (gg_num (params, "scale", 100), 1.0, 1000.0);
      n->place[3] = (gfloat) CLAMP (gg_num (params, "opacity", 100), 0.0, 100.0);
      if (n->enabled && f && f->k == GJ_STR && f->str[0]) {
        n->pic = gcc_picture_get (f->str, &err);
        if (!n->pic) {
          g_ptr_array_add (g->warnings, g_strdup_printf ("node %s: %s", n->id,
                  err ? err->message : "picture not loaded"));
          g_clear_error (&err);
        }
      }
      break;
    }
    default:
      break;
  }
}

/* A Media node's picture in a frame of w x h: its pass; -> the level of it */
G_GNUC_UNUSED static gint
gg_media_pass (const GgNode * n, gint w, gint h, GgFxPass * p)
{
  const gdouble pw = n->pic->lev[0].w, ph = n->pic->lev[0].h;
  const gdouble sx = w / pw, sy = h / ph;
  const gdouble k = n->fit == 1 ? MAX (sx, sy) : MIN (sx, sy);
  const gdouble z = n->place[2] / 100.0;
  const gdouble W = (n->fit == 2 ? sx : k) * pw * z;
  const gdouble H = (n->fit == 2 ? sy : k) * ph * z;
  gint l = 0;
  memset (p, 0, sizeof (*p));
  p->kind = GG_FP_PICTURE;
  p->in = p->in2 = GG_FX_SRC;
  p->w = w;
  p->h = h;
  p->unprem = 1.0f;
  p->p[0] = (gfloat) (w / W);
  p->p[1] = (gfloat) (h / H);
  p->p[2] = 0.5f + n->place[0] / 100.0f;
  p->p[3] = 0.5f + n->place[1] / 100.0f;
  p->p[4] = (gfloat) W;
  p->p[5] = (gfloat) H;
  p->p[6] = n->place[3] / 100.0f;
  while (l + 1 < n->pic->n && n->pic->lev[l + 1].w >= W
      && n->pic->lev[l + 1].h >= H)
    l++;
  p->dx = 1.0f / (gfloat) n->pic->lev[l].w;     /* one point of the picture */
  p->dy = 1.0f / (gfloat) n->pic->lev[l].h;
  return l;
}

/* --- plan building --- */

/* w[0] of a GG_OP_CHANNELS: 0..2 = that channel in all three, 3 = three
 * pictures' channels together, 4 = the picture with its alpha times the key */
#define GG_CH_ALPHA 4.0f

typedef struct
{
  GgGraph *g;
  gint *state;                  /* cycle check: 0 new, 1 on stack, 2 done */
  gint *defined;                /* -1 unknown, 0 no, 1 yes */
  gint *slot;                   /* node -> slot, -1 not emitted */
  gint *key;                    /* node -> key slot, -1 none, -2 not emitted */
  GArray *ops;
} GgBuild;

static gboolean
gg_has_cycle_from (GgBuild * b, gint i)
{
  GgNode *n = &b->g->nodes[i];
  if (b->state[i] == 1)
    return TRUE;
  if (b->state[i] == 2)
    return FALSE;
  b->state[i] = 1;
  for (gint p = 0; p < n->n_ports; p++)
    if (n->from[p] >= 0 && gg_has_cycle_from (b, n->from[p]))
      return TRUE;
  if (n->key_from >= 0 && gg_has_cycle_from (b, n->key_from))
    return TRUE;
  b->state[i] = 2;
  return FALSE;
}

static gboolean
gg_defined (GgBuild * b, gint from)
{
  if (from == GG_FROM_SRC)
    return TRUE;
  if (from < 0)
    return FALSE;
  if (b->defined[from] < 0) {
    GgNode *n = &b->g->nodes[from];
    gboolean d = FALSE;
    if (n->type == GG_NODE_MEDIA) {
      d = n->pic != NULL;
    } else if (gg_is_mixer (n->type)) {
      for (gint p = 0; p < n->n_ports && !d; p++)
        d = gg_defined (b, n->from[p]);
    } else {
      d = n->n_ports > 0 && gg_defined (b, n->from[0]);
    }
    b->defined[from] = d ? 1 : 0;
  }
  return b->defined[from] == 1;
}

static gint
gg_new_op (GgBuild * b, GgOpKind kind, gint node)
{
  GgOp op;
  memset (&op, 0, sizeof (op));
  op.kind = kind;
  op.node = node;
  op.out = b->g->n_slots++;
  op.key = -1;
  g_array_append_val (b->ops, op);
  return b->ops->len - 1;
}

static gint gg_emit (GgBuild * b, gint from);

/* Does the node change only a part of its input (or at a strength)? */
static gboolean
gg_key_active (const GgNode * n)
{
  return gg_matte_active (&n->matte) || n->key.own || n->key_from >= 0;
}

/* The slot of node i's key; -1: it has none (everything is selected). */
static gint
gg_emit_key (GgBuild * b, gint i)
{
  GgNode *n = &b->g->nodes[i];
  gint r = -1;

  if (b->key[i] != -2)
    return b->key[i];
  if (n->type == GG_NODE_KEYMIX) {
    for (gint p = 0; p < n->n_ports; p++) {
      const gint s = n->from[p] >= 0 ? gg_emit_key (b, n->from[p]) : -1;
      GgOp *op = b->ops->len ? &g_array_index (b->ops, GgOp,
          b->ops->len - 1) : NULL;
      if (s < 0)
        continue;
      if (r < 0 || op->out != r || op->n_in >= GG_MAX_IN) {
        const gint o = gg_new_op (b, GG_OP_KEYMIX, i);  /* may move ops */
        op = &g_array_index (b->ops, GgOp, o);
        if (r >= 0) {
          op->in[0] = r;
          op->w[0] = -1.0f;
          op->n_in = 1;
        }
        r = op->out;
      }
      op->in[op->n_in] = s;
      op->w[op->n_in++] = (gfloat) n->codes[p];
    }
  } else if (n->type == GG_NODE_CORRECTOR && !n->enabled) {
    r = n->key_from >= 0 ? gg_emit_key (b, n->key_from) : -1;
  } else if (n->type == GG_NODE_CORRECTOR && gg_defined (b, i)) {
    const gint img = gg_emit (b, n->from[0]);
    const gint kin = n->key_from >= 0 ? gg_emit_key (b, n->key_from) : -1;
    const gint o = gg_new_op (b, GG_OP_KEY, i);
    GgOp *op = &g_array_index (b->ops, GgOp, o);
    op->in[op->n_in++] = img;
    if (kin >= 0)
      op->in[op->n_in++] = kin;
    r = op->out;
    n->img_slot = img;
  }
  b->key[i] = n->key_slot = r;
  return r;
}

/* The key slot a corrector's result is mixed by, -1 = the op does it itself
 * (a plain matte or none). */
static gint
gg_mix_key (GgBuild * b, gint i)
{
  const GgNode *n = &b->g->nodes[i];
  if (n->key.own || n->key_from >= 0 || (n->key_wanted && gg_key_active (n))
      || (n->key.finesse && n->matte.qual > 0))
    return gg_emit_key (b, i);
  return -1;
}

/* Can the node's picture have another alpha than the clip's? */
static gboolean
gg_own_alpha (GgBuild * b, gint i)
{
  const GgNode *n;
  if (i < 0)
    return FALSE;
  n = &b->g->nodes[i];
  if (n->type == GG_NODE_MEDIA)
    return TRUE;
  for (gint k = 0; n->type == GG_NODE_CORRECTOR && n->enabled
      && !gg_key_active (n) && k < n->n_fx; k++)
    if (n->fx[k].type == GG_FX_CROP || n->fx[k].type == GG_FX_ROTATE)
      return TRUE;
  for (gint p = 0; p < n->n_ports; p++) {
    if (!gg_defined (b, n->from[p]))
      continue;
    if (gg_own_alpha (b, n->from[p]))
      return TRUE;
    if (n->type != GG_NODE_LAYER)
      break;                    /* the others take that of the first input */
  }
  return FALSE;
}

/* The node's composite mode and matte over its input. */
static gint
gg_emit_finish (GgBuild * b, gint i, gint input, gint result)
{
  const gint ck = gg_mix_key (b, i);
  const gint ci = gg_new_op (b, GG_OP_COMPOSITE, i);
  GgOp *c = &g_array_index (b->ops, GgOp, ci);
  c->n_in = 2;
  c->in[0] = input;
  c->in[1] = result;
  c->key = ck;
  return c->out;
}

static gint
gg_emit_node (GgBuild * b, gint i)
{
  GgNode *n = &b->g->nodes[i];

  if (n->type == GG_NODE_MEDIA) {
    const gint mi = gg_new_op (b, GG_OP_MEDIA, i);
    GgOp *m = &g_array_index (b->ops, GgOp, mi);
    m->n_in = 1;
    return m->out;
  }
  if (!gg_is_mixer (n->type)) {
    gint s = gg_emit (b, n->from[0]);
    const gint input = s;
    gboolean finish = FALSE;    /* mode and matte in an op of their own */
    if (n->type == GG_NODE_CORRECTOR && n->enabled && n->n_fx > 0) {
      for (gint k = 0; k < n->n_fx; k++) {
        const gint fi = gg_new_op (b, GG_OP_FX, i);
        GgOp *f = &g_array_index (b->ops, GgOp, fi);
        f->n_in = 1;
        f->in[0] = s;
        f->w[0] = (gfloat) k;
        s = f->out;
      }
      if (!n->deferred && (n->mode != GG_BLEND_NORMAL || gg_key_active (n)))
        n->deferred = finish = TRUE;
    }
    gboolean pass = !n->enabled || n->type == GG_NODE_UNKNOWN;
    if (n->type == GG_NODE_CORRECTOR && n->k.neutral && !n->use_curves
        && n->md == 0.0f && (n->mode == GG_BLEND_NORMAL || n->deferred))
      pass = TRUE;
    if (n->type == GG_NODE_LUT3D && (!n->lut || n->intensity <= 0.0f))
      pass = TRUE;
    if (n->enabled && n->composite_of >= 0) {
      const gint base = gg_emit (b, b->g->nodes[n->composite_of].from[0]);
      if (!pass) {
        const gint li = gg_new_op (b, GG_OP_LUT3D, i);
        GgOp *l = &g_array_index (b->ops, GgOp, li);
        l->n_in = 1;
        l->in[0] = s;
        s = l->out;
      }
      const gint ck = gg_mix_key (b, n->composite_of);
      const gint ci = gg_new_op (b, GG_OP_COMPOSITE, n->composite_of);
      GgOp *c = &g_array_index (b->ops, GgOp, ci);
      c->n_in = 2;
      c->in[0] = base;
      c->in[1] = s;
      c->key = ck;
      return c->out;
    }
    if (pass)
      return finish ? gg_emit_finish (b, i, input, s) : s;
    if (n->type == GG_NODE_CHANNEL) {
      const gint ci = gg_new_op (b, GG_OP_CHANNELS, i);
      GgOp *c = &g_array_index (b->ops, GgOp, ci);
      c->n_in = 1;
      c->in[0] = s;
      c->w[0] = (gfloat) n->channel;
      return c->out;
    }
    gint blur = -1;
    if (n->type == GG_NODE_CORRECTOR && n->md != 0.0f) {
      blur = s;
      for (gint k = GG_OP_MD_DOWN; k <= GG_OP_MD_BLUR_V; k++) {
        const gint mi = gg_new_op (b, (GgOpKind) k, i); /* may move ops */
        GgOp *m = &g_array_index (b->ops, GgOp, mi);
        m->n_in = 1;
        m->in[0] = blur;
        blur = m->out;
      }
    }
    const gint nk = n->type == GG_NODE_CORRECTOR && !n->deferred ?
        gg_mix_key (b, i) : -1;
    gint o = gg_new_op (b, n->type == GG_NODE_CORRECTOR ? GG_OP_CORRECTOR :
        GG_OP_LUT3D, i);
    GgOp *op = &g_array_index (b->ops, GgOp, o);
    op->n_in = 1;
    op->in[0] = s;
    op->key = nk;
    if (blur >= 0)
      op->in[op->n_in++] = blur;
    return finish ? gg_emit_finish (b, i, input, op->out) : op->out;
  }

  if (n->type == GG_NODE_COMBINER && n->enabled) {
    gint in[3];
    for (gint p = 0; p < 3; p++)
      in[p] = p < n->n_ports && gg_defined (b, n->from[p]) ?
          gg_emit (b, n->from[p]) : -1;
    const gint ci = gg_new_op (b, GG_OP_CHANNELS, i);
    GgOp *c = &g_array_index (b->ops, GgOp, ci);
    c->n_in = 3;
    c->w[0] = 3.0f;
    for (gint p = 0; p < 3; p++) {
      c->in[p] = MAX (in[p], 0);
      c->w[p + 1] = in[p] >= 0 ? 1.0f : 0.0f;
    }
    return c->out;
  }

  /* mixer: the inputs that have a value, in port order */
  gint *ins = g_new (gint, n->n_ports);
  gint m = 0;
  for (gint p = 0; p < n->n_ports; p++)
    if (gg_defined (b, n->from[p]))
      ins[m++] = n->from[p];
  if (!n->enabled || m == 1) {
    gint s = gg_emit (b, ins[0]);
    g_free (ins);
    return s;
  }
  gint *slots = g_new (gint, m);
  gboolean over = FALSE;
  for (gint k = 0; n->type == GG_NODE_LAYER && k < m && !over; k++)
    over = gg_own_alpha (b, ins[k]);
  for (gint k = 0; k < m; k++)
    slots[k] = gg_emit (b, ins[k]);
  g_free (ins);

  gint prev = -1, k = 0;
  while (k < m) {
    gint o = gg_new_op (b, n->type == GG_NODE_PARALLEL ? GG_OP_SUM :
        GG_OP_LAYER, i);
    GgOp *op = &g_array_index (b->ops, GgOp, o);
    if (prev >= 0) {
      op->in[0] = prev;
      op->w[0] = 1.0f;          /* the partial sum is already weighted */
      op->n_in = 1;
    }
    while (op->n_in < GG_MAX_IN && k < m) {
      op->in[op->n_in] = slots[k++];
      op->w[op->n_in] = 1.0f / (gfloat) m;
      op->n_in++;
    }
    if (n->type == GG_NODE_LAYER)
      op->w[0] = over ? 1.0f : 0.0f;
    prev = op->out;
  }
  g_free (slots);
  return prev;
}

static gint
gg_emit (GgBuild * b, gint from)
{
  if (from == GG_FROM_SRC)
    return 0;
  if (b->slot[from] < 0)
    b->slot[from] = gg_emit_node (b, from);
  return b->slot[from];
}

static void
gg_fail (GgGraph * g, gchar * why)
{
  if (!g->error)
    g->error = why;
  else
    g_free (why);
  g->valid = FALSE;
}

/* "keyMixers": [{"id", "params": {"inputs": [{"mode": "add" | "subtract" |
 * "intersect", "invert": bool}, ...]}}] and "keyLinks": [{"from", "to",
 * "port"}] - the blue side of the graph, apart from the picture's "links".
 * Mixers become nodes after the picture's ones. A link to "out" makes the
 * element's output as opaque as that key (times what the picture was). */
static void
gg_parse_keys (GgGraph * g, const GjVal * mixers, const GjVal * links)
{
  for (guint i = 0; mixers && mixers->k == GJ_ARR && i < mixers->n; i++) {
    const GjVal *id = gj_get (mixers->items[i], "id");
    const GjVal *in = gj_get (gj_get (mixers->items[i], "params"), "inputs");
    GgNode *n = &g->nodes[g->n_nodes];
    if (!id || id->k != GJ_STR || !id->str[0]
        || gg_find_node (g, id->str) >= 0) {
      gg_fail (g, g_strdup_printf ("key mixer %u: missing or used id", i));
      return;
    }
    n->id = g_strdup (id->str);
    n->type = GG_NODE_KEYMIX;
    n->enabled = TRUE;
    n->curve_row = n->composite_of = n->key_from = n->key_slot =
        n->img_slot = -1;
    n->codes = g_new0 (gint, GG_MAX_PORTS);
    for (guint p = 0; in && in->k == GJ_ARR && p < in->n && p < GG_MAX_PORTS;
        p++) {
      const GjVal *mv = gj_get (in->items[p], "mode");
      const gchar *ms = mv && mv->k == GJ_STR ? mv->str : "add";
      n->codes[p] = strcmp (ms, "subtract") == 0 ? GG_KM_SUBTRACT
          : strcmp (ms, "intersect") == 0 ? GG_KM_INTERSECT : GG_KM_ADD;
      if (gg_bool (in->items[p], "invert"))
        n->codes[p] += GG_KM_INVERT;
    }
    g->n_nodes++;
  }
  for (guint i = 0; links && links->k == GJ_ARR && i < links->n; i++) {
    const GjVal *from = gj_get (links->items[i], "from");
    const GjVal *to = gj_get (links->items[i], "to");
    const gdouble port = gg_num (links->items[i], "port", 0);
    const gint f = from && from->k == GJ_STR ? gg_find_node (g, from->str) : -1;
    const gint t = to && to->k == GJ_STR ? gg_find_node (g, to->str) : -1;
    GgNode *n = t >= 0 ? &g->nodes[t] : NULL;
    if (f >= 0 && to && to->k == GJ_STR && strcmp (to->str, "out") == 0
        && port == 0 && g->alpha_from < 0
        && (g->nodes[f].type == GG_NODE_CORRECTOR
            || g->nodes[f].type == GG_NODE_KEYMIX)) {
      g->alpha_from = f;
      continue;
    }
    if (f < 0 || !n || port != floor (port) || port < 0 || port >= GG_MAX_PORTS
        || (g->nodes[f].type != GG_NODE_CORRECTOR
            && g->nodes[f].type != GG_NODE_KEYMIX)
        || (n->type != GG_NODE_KEYMIX && (n->type != GG_NODE_CORRECTOR
                || port != 0 || n->key_from >= 0))
        || (n->type == GG_NODE_KEYMIX && port < n->n_ports
            && n->from[(gint) port] != GG_FROM_NONE)) {
      gg_fail (g, g_strdup_printf ("key link %u: bad end, port or a second "
              "link into an input", i));
      return;
    }
    if (n->type == GG_NODE_KEYMIX)
      gg_set_input (n, (gint) port, f);
    else
      n->key_from = f;
  }
}

/* Parses `json` into a graph and builds its plan. Never NULL: an invalid
 * graph has valid = FALSE, error set, no ops (passthrough). The key of the
 * node `probe` (or NULL / "") is made even when the picture does not need it. */
static GgGraph *
gg_graph_build (const GjVal * root, const gchar * probe)
{
  GgGraph *g = g_new0 (GgGraph, 1);
  const GjVal *nodes, *links, *kmix;
  gint n_mix;

  g->refcount = 1;
  g->valid = TRUE;
  g->warnings = g_ptr_array_new_with_free_func (g_free);
  g->out_from = GG_FROM_NONE;
  g->alpha_from = g->cut_from = g->cut_slot = -1;

  if (!root || root->k != GJ_OBJ) {
    gg_fail (g, g_strdup ("graph is not a JSON object"));
    goto done;
  }
  nodes = gj_get (root, "nodes");
  links = gj_get (root, "links");
  if (nodes && nodes->k != GJ_ARR) {
    gg_fail (g, g_strdup ("\"nodes\" is not an array"));
    goto done;
  }
  if (links && links->k != GJ_ARR && links->k != GJ_NULL) {
    gg_fail (g, g_strdup ("\"links\" is not an array"));
    goto done;
  }
  if (links && links->k == GJ_NULL)
    links = NULL;

  kmix = gj_get (root, "keyMixers");
  n_mix = kmix && kmix->k == GJ_ARR ? (gint) kmix->n : 0;
  g->n_nodes = nodes ? (gint) nodes->n : 0;
  if (g->n_nodes + n_mix > GG_MAX_NODES) {
    g->n_nodes = 0;
    gg_fail (g, g_strdup ("too many nodes"));
    goto done;
  }
  g->nodes = g_new0 (GgNode, MAX (g->n_nodes + n_mix, 1));
  for (gint i = 0; i < g->n_nodes; i++) {
    const GjVal *nv = nodes->items[i];
    const GjVal *id = gj_get (nv, "id"), *type = gj_get (nv, "type");
    const GjVal *en = gj_get (nv, "enabled");
    GgNode *n = &g->nodes[i];
    n->curve_row = -1;
    n->composite_of = -1;
    n->key_from = n->key_slot = n->img_slot = -1;
    n->id = g_strdup (id && id->k == GJ_STR ? id->str : "");
    if (!n->id[0] || strcmp (n->id, "src") == 0 || strcmp (n->id, "out") == 0) {
      gg_fail (g, g_strdup_printf ("node %d: missing or reserved id '%s'", i,
              n->id));
      continue;
    }
    if (gg_find_node (g, n->id) != i) {
      gg_fail (g, g_strdup_printf ("duplicate node id '%s'", n->id));
      continue;
    }
    n->type = GG_NODE_UNKNOWN;
    if (type && type->k == GJ_STR) {
      if (strcmp (type->str, "corrector") == 0) n->type = GG_NODE_CORRECTOR;
      else if (strcmp (type->str, "lut3d") == 0) n->type = GG_NODE_LUT3D;
      else if (strcmp (type->str, "parallel") == 0) n->type = GG_NODE_PARALLEL;
      else if (strcmp (type->str, "layer") == 0) n->type = GG_NODE_LAYER;
      else if (strcmp (type->str, "channel") == 0) n->type = GG_NODE_CHANNEL;
      else if (strcmp (type->str, "media") == 0) n->type = GG_NODE_MEDIA;
      else if (strcmp (type->str, "combiner") == 0) n->type = GG_NODE_COMBINER;
    }
    n->enabled = !(en && en->k == GJ_FALSE);
  }
  if (!g->valid)
    goto done;

  if (!links) {
    /* serial chain in array order */
    for (gint i = 0; i < g->n_nodes; i++)
      gg_set_input (&g->nodes[i], 0, i == 0 ? GG_FROM_SRC : i - 1);
    g->out_from = g->n_nodes ? g->n_nodes - 1 : GG_FROM_SRC;
  } else {
    for (guint li = 0; li < links->n; li++) {
      const GjVal *lv = links->items[li];
      const GjVal *from = gj_get (lv, "from"), *to = gj_get (lv, "to");
      const GjVal *port = gj_get (lv, "port");
      gint f, t, p = 0;
      if (!from || from->k != GJ_STR || !to || to->k != GJ_STR) {
        gg_fail (g, g_strdup_printf ("link %u: from/to missing", li));
        break;
      }
      if (port) {
        if (port->k != GJ_NUM || port->num < 0 || port->num >= GG_MAX_PORTS
            || port->num != floor (port->num)) {
          gg_fail (g, g_strdup_printf ("link %u: bad port", li));
          break;
        }
        p = (gint) port->num;
      }
      if (strcmp (from->str, "src") == 0)
        f = GG_FROM_SRC;
      else if ((f = gg_find_node (g, from->str)) < 0) {
        gg_fail (g, g_strdup_printf ("link %u: unknown node '%s'", li,
                from->str));
        break;
      }
      if (strcmp (to->str, "out") == 0) {
        if (p != 0 || g->out_from != GG_FROM_NONE) {
          gg_fail (g, g_strdup_printf ("link %u: out has one input (port 0)",
                  li));
          break;
        }
        g->out_from = f;
        continue;
      }
      if ((t = gg_find_node (g, to->str)) < 0) {
        gg_fail (g, g_strdup_printf ("link %u: unknown node '%s'", li,
                to->str));
        break;
      }
      GgNode *tn = &g->nodes[t];
      if (tn->type == GG_NODE_MEDIA) {
        gg_fail (g, g_strdup_printf ("link %u: '%s' has no input", li,
                tn->id));
        break;
      }
      if (!gg_is_mixer (tn->type) && p != 0) {
        gg_fail (g, g_strdup_printf ("link %u: node '%s' has one input", li,
                tn->id));
        break;
      }
      if (tn->type == GG_NODE_COMBINER && p > 2) {
        gg_fail (g, g_strdup_printf ("link %u: combiner '%s' has three inputs",
                li, tn->id));
        break;
      }
      if (p < tn->n_ports && tn->from[p] != GG_FROM_NONE) {
        gg_fail (g, g_strdup_printf ("link %u: port %d of '%s' already has a "
                "link", li, p, tn->id));
        break;
      }
      gg_set_input (tn, p, f);
    }
  }
  if (g->valid)
    gg_parse_keys (g, kmix, gj_get (root, "keyLinks"));
  if (g->valid) {
    const GjVal *cut = gj_get (root, "cut");
    const gint c = cut && cut->k == GJ_STR ? gg_find_node (g, cut->str) : -1;
    if (c >= 0 && g->nodes[c].type == GG_NODE_CORRECTOR && g->nodes[c].enabled)
      g->cut_from = c;
  }
  if (!g->valid)
    goto done;

  {
    GgBuild b = { g, NULL, NULL, NULL, NULL, NULL };
    gint nn = MAX (g->n_nodes, 1);
    b.state = g_new0 (gint, nn);
    b.defined = g_new (gint, nn);
    b.slot = g_new (gint, nn);
    b.key = g_new (gint, nn);
    for (gint i = 0; i < nn; i++) {
      b.defined[i] = b.slot[i] = -1;
      b.key[i] = -2;
    }
    for (gint i = 0; i < g->n_nodes && g->valid; i++)
      if (gg_has_cycle_from (&b, i))
        gg_fail (g, g_strdup_printf ("cycle through node '%s'",
                g->nodes[i].id));
    if (g->valid) {
      const gint pn = probe && *probe ? gg_find_node (g, probe) : -1;
      for (gint i = 0; i < g->n_nodes; i++)
        if (g->nodes[i].type != GG_NODE_KEYMIX)
          gg_node_params (g, &g->nodes[i], gj_get (nodes->items[i], "params"));
      /* no matte, normal mode: nothing to do after the node's LUT */
      for (gint i = 0; i < g->n_nodes; i++) {
        GgNode *l = &g->nodes[i];
        GgNode *c = l->composite_of >= 0 ? &g->nodes[l->composite_of] : NULL;
        if (c && c->mode == GG_BLEND_NORMAL && !gg_key_active (c)) {
          c->deferred = FALSE;
          l->composite_of = -1;
        }
      }
      b.ops = g_array_new (FALSE, TRUE, sizeof (GgOp));
      g->n_slots = 1;
      if (pn >= 0 && g->nodes[pn].type == GG_NODE_CORRECTOR
          && g->nodes[pn].enabled && gg_defined (&b, pn)) {
        g->nodes[pn].key_wanted = TRUE;
        gg_emit_key (&b, pn);
      }
      g->final_slot = gg_defined (&b, g->out_from) ? gg_emit (&b, g->out_from)
          : 0;
      if (g->alpha_from >= 0) {
        const gint ak = gg_emit_key (&b, g->alpha_from);
        if (ak >= 0) {          /* (< 0: everything is selected) */
          const gint ai = gg_new_op (&b, GG_OP_CHANNELS, g->alpha_from);
          GgOp *a = &g_array_index (b.ops, GgOp, ai);
          a->n_in = 1;
          a->in[0] = g->final_slot;
          a->w[0] = GG_CH_ALPHA;
          a->key = ak;
          g->final_slot = a->out;
        }
      }
      if (g->cut_from >= 0) {
        const GgNode *cn = &g->nodes[g->cut_from];
        const gint ck = gg_key_active (cn) || cn->key_from >= 0 ?
            gg_emit_key (&b, g->cut_from) : -1;
        if (ck >= 0) {          /* (else nothing was chosen to be cut out) */
          const gint ci = gg_new_op (&b, GG_OP_CHANNELS, g->cut_from);
          GgOp *c = &g_array_index (b.ops, GgOp, ci);
          c->n_in = 1;
          c->in[0] = g->final_slot;
          c->w[0] = GG_CH_ALPHA;
          c->key = ck;
          g->cut_slot = c->out;
        }
      }
      g->n_ops = b.ops->len;
      g->ops = (GgOp *) g_array_free (b.ops, FALSE);
      g->node_slot = g_new (gint, nn);
      for (gint i = 0; i < nn; i++)
        g->node_slot[i] = i < g->n_nodes ? b.slot[i] : -1;
    }
    g_free (b.state);
    g_free (b.defined);
    g_free (b.slot);
    g_free (b.key);
  }

done:
  if (!g->valid) {
    g_free (g->ops);
    g->ops = NULL;
    g->n_ops = 0;
    g->n_slots = 1;
    g->final_slot = 0;
    g->cut_slot = -1;
  }
  g->last_use = g_new (gint, MAX (g->n_slots, 1));
  for (gint s = 0; s < g->n_slots; s++)
    g->last_use[s] = -1;
  for (gint o = 0; o < g->n_ops; o++) {
    for (gint k = 0; k < g->ops[o].n_in; k++)
      g->last_use[g->ops[o].in[k]] = o;
    if (g->ops[o].key >= 0)
      g->last_use[g->ops[o].key] = o;
  }
  g->last_use[g->final_slot] = g->n_ops;
  if (g->cut_slot >= 0)
    g->last_use[g->cut_slot] = g->n_ops;
  for (gint o = 0; o < g->n_ops; o++) {
    GgNode *n = &g->nodes[g->ops[o].node];
    if (g->ops[o].kind == GG_OP_CORRECTOR && n->use_curves && n->curve_row < 0)
{
      n->curve_row = g->n_curve_rows;
      g->n_curve_rows += GCC_GRADE_TABLE_ROWS;
    }
  }
  return g;
}

G_GNUC_UNUSED static GgGraph *
gg_graph_new (const gchar * json, const gchar * probe)
{
  GgGraph *g;
  GjVal *root;
  GArray *anim;

  if (!json || !*json) {
    /* no graph yet (element default): passthrough, not an error */
    g = g_new0 (GgGraph, 1);
    g->refcount = 1;
    g->valid = TRUE;
    g->warnings = g_ptr_array_new_with_free_func (g_free);
    g->out_from = GG_FROM_NONE;
    g->alpha_from = g->cut_from = g->cut_slot = -1;
    g->n_slots = 1;
    g->last_use = g_new0 (gint, 1);
    return g;
  }
  root = gj_parse (json);
  anim = g_array_new (FALSE, FALSE, sizeof (GjAnim));
  g_array_set_clear_func (anim, gj_anim_clear);
  gj_anim_collect ((GjVal *) gj_get (root, "nodes"), anim);
  g = gg_graph_build (root, probe);
  if (g->valid && anim->len > 0) {
    g->anim = anim;
    g->doc = root;
    g->probe = g_strdup (probe);
  } else {
    g_array_unref (anim);
    gj_free (root);
  }
  return g;
}

/* The graph for a frame at media time `t` (s): g itself, or for a keyframed
 * one the graph with that time's values, made again only when a value differs
 * from the last frame's. Transfer full. Streaming / GL thread only: g->doc
 * and g->cur belong to the thread that renders. */
G_GNUC_UNUSED static GgGraph *
gg_graph_at (GgGraph * g, gdouble t)
{
  gboolean same = g->cur != NULL;
  GgGraph *n;

  if (!g->anim)
    return gg_graph_ref (g);
  for (guint i = 0; i < g->anim->len; i++) {
    GjAnim *a = &g_array_index (g->anim, GjAnim, i);
    const gdouble x = gj_anim_at (a, t);
    if (x != a->v->num) {
      a->v->num = x;
      same = FALSE;
    }
  }
  if (same)
    return gg_graph_ref (g->cur);
  n = gg_graph_build (g->doc, g->probe);
  /* the CPU tables of correctors that did not change move over */
  for (gint i = 0; g->cur && i < n->n_nodes && i < g->cur->n_nodes; i++) {
    GgNode *a = &g->cur->nodes[i], *b = &n->nodes[i];
    if (b->type != GG_NODE_CORRECTOR || memcmp (&a->k, &b->k, sizeof (a->k))
        || a->use_curves != b->use_curves
        || memcmp (a->curve_table, b->curve_table, sizeof (a->curve_table)))
      continue;
    b->chan = a->chan;
    b->ref = a->ref;
    a->chan = a->ref = NULL;
  }
  gg_graph_unref (g->cur);
  g->cur = n;
  return gg_graph_ref (n);
}

/* Media time of a buffer inside a clip's top effect: stream time (clip-start
 * relative, see gstglcurves.c) + the clip's in-point ("time-offset"). */
G_GNUC_UNUSED static gdouble
gg_media_time (const GstSegment * seg, GstClockTime pts, gint64 offset)
{
  GstClockTime st = gst_segment_to_stream_time (seg, GST_FORMAT_TIME, pts);
  if (!GST_CLOCK_TIME_IS_VALID (st))
    st = GST_CLOCK_TIME_IS_VALID (pts) ? pts : 0;
  return ((gdouble) st + (gdouble) offset) / GST_SECOND;
}

/* The finished masks of the last frames, so that a change of the grade on a
 * standing picture does not make them again. Belongs to the element. */
#define GG_OBJ_CACHE 8
typedef struct
{
  struct
  {
    GccObjFile *file;
    gint i;
    gdouble grow, soft;
    GccObjField *field;
  } e[GG_OBJ_CACHE];
  gint next;
} GgObjCache;

G_GNUC_UNUSED static void
gg_obj_cache_clear (GgObjCache * c)
{
  for (gint i = 0; i < GG_OBJ_CACHE; i++) {
    gcc_obj_file_unref (c->e[i].file);
    gcc_obj_field_unref (c->e[i].field);
  }
  memset (c, 0, sizeof (*c));
}

static GccObjField *
gg_obj_field (GgObjCache * c, GccObjFile * f, gint i, gdouble grow,
    gdouble soft)
{
  guint8 *raw;
  gint n;
  for (n = 0; n < GG_OBJ_CACHE; n++)
    if (c->e[n].file == f && c->e[n].i == i && c->e[n].grow == grow
        && c->e[n].soft == soft)
      return gcc_obj_field_ref (c->e[n].field);
  raw = gcc_obj_file_load (f, i);
  if (!raw)
    return NULL;
  n = c->next;
  c->next = (n + 1) % GG_OBJ_CACHE;
  gcc_obj_file_unref (c->e[n].file);
  gcc_obj_field_unref (c->e[n].field);
  c->e[n].file = gcc_obj_file_ref (f);
  c->e[n].i = i;
  c->e[n].grow = grow;
  c->e[n].soft = soft;
  c->e[n].field = gcc_obj_field_new (raw, gcc_obj_file_entry (f, i),
      gcc_obj_file_head (f)->width, gcc_obj_file_head (f)->height, grow, soft);
  return gcc_obj_field_ref (c->e[n].field);
}

/* m: a point of what `from` gives -> that of the recording, after the Flips and
 * Rotates on the way (the first input of a mixer counts). One that only works
 * on a part of the picture does not turn the picture. */
static void
gg_turn_of (const GgGraph * g, gint from, gint w, gint h, gfloat m[4])
{
  m[0] = m[3] = 1.0f;
  m[1] = m[2] = 0.0f;
  if (from < 0)
    return;
  const GgNode *n = &g->nodes[from];
  for (gint p = 0; p < n->n_ports; p++)
    if (n->from[p] != GG_FROM_NONE) {
      gg_turn_of (g, n->from[p], w, h, m);
      break;
    }
  for (gint k = 0; n->enabled && !gg_key_active (n) && k < n->n_fx; k++) {
    gfloat f[4], r[4];
    if (!gg_fx_turn (&n->fx[k], w, h, f))
      continue;
    r[0] = m[0] * f[0] + m[1] * f[2];
    r[1] = m[0] * f[1] + m[1] * f[3];
    r[2] = m[2] * f[0] + m[3] * f[2];
    r[3] = m[2] * f[1] + m[3] * f[3];
    memcpy (m, r, sizeof (r));
  }
}

/* Sets the object masks of media time t (s) in g, a picture of w x h. By the rendering thread,
 * before it uses the graph.
 * Where the frames of the media do not begin when those of the timeline do
 * (trimmed between two frames, another frame rate), videorate chose what is
 * shown: the first picture after a seek is the frame that has begun then, on
 * the way it is the frame that begins closest to the time. */
G_GNUC_UNUSED static void
gg_objects_at (GgGraph * g, GgObjCache * c, gdouble t, gboolean first, gint w,
    gint h)
{
  for (gint i = 0; i < g->n_nodes; i++) {
    GgObj *o = g->nodes[i].matte.obj;
    if (!o)
      continue;
    g_clear_pointer (&o->field, gcc_obj_field_unref);
    gg_turn_of (g, g->nodes[i].n_ports > 0 ? g->nodes[i].from[0] : GG_FROM_SRC,
        w, h, o->m);
    /* the very frame in any file, before the frame beside in a later one */
    for (gint k = 2 * o->n - 1; k >= 0 && !o->field; k--) {
      const gboolean beside = k < o->n;
      const gint f = k % o->n;
      gint at;
      /* a click's file comes when the model is ready */
      if (!o->file[f])
        o->file[f] = gcc_obj_file_get (o->path[f], NULL);
      at = o->file[f] ? gcc_obj_file_at (o->file[f], t, !first) : -1;
      if (at >= 0 && (beside
              || gcc_obj_is_frame (gcc_obj_file_entry (o->file[f], at)->us,
                  gcc_obj_file_head (o->file[f])->gap, t, !first)))
        o->field = gg_obj_field (c, o->file[f], at, o->grow, o->soft);
    }
  }
}

/* ------------------------------------------------------------------ */
/* Blend modes, C side (the GLSL twin is in gstglgradegraph.c)        */
/* ------------------------------------------------------------------ */

static inline gfloat
gg_lum (const gfloat c[3])
{
  return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

static inline void
gg_clip_color (gfloat c[3])
{
  gfloat l = gg_lum (c);
  gfloat n = MIN (MIN (c[0], c[1]), c[2]);
  gfloat x = MAX (MAX (c[0], c[1]), c[2]);
  if (n < 0.0f && l - n > 1e-6f) {
    gfloat q = l / (l - n);
    for (int i = 0; i < 3; i++)
      c[i] = l + (c[i] - l) * q;
  }
  if (x > 1.0f && x - l > 1e-6f) {
    gfloat q = (1.0f - l) / (x - l);
    for (int i = 0; i < 3; i++)
      c[i] = l + (c[i] - l) * q;
  }
}

/* out = SetLum (c, l) */
static inline void
gg_set_lum (const gfloat c[3], gfloat l, gfloat out[3])
{
  gfloat d = l - gg_lum (c);
  for (int i = 0; i < 3; i++)
    out[i] = c[i] + d;
  gg_clip_color (out);
}

static inline gfloat
gg_blend1 (GgBlend mode, gfloat b, gfloat s)
{
  switch (mode) {
    case GG_BLEND_ADD: return MIN (b + s, 1.0f);
    case GG_BLEND_SUBTRACT: return MAX (b - s, 0.0f);
    case GG_BLEND_MULTIPLY: return b * s;
    case GG_BLEND_SCREEN: return 1.0f - (1.0f - b) * (1.0f - s);
    case GG_BLEND_OVERLAY:
      return b <= 0.5f ? 2.0f * b * s : 1.0f - 2.0f * (1.0f - b) * (1.0f - s);
    case GG_BLEND_HARDLIGHT:
      return s <= 0.5f ? 2.0f * b * s : 1.0f - 2.0f * (1.0f - b) * (1.0f - s);
    case GG_BLEND_SOFTLIGHT:
      if (s <= 0.5f)
        return b - (1.0f - 2.0f * s) * b * (1.0f - b);
      else {
        gfloat d = b <= 0.25f ? ((16.0f * b - 12.0f) * b + 4.0f) * b : sqrtf (b);
        return b + (2.0f * s - 1.0f) * (d - b);
      }
    case GG_BLEND_DIFFERENCE: return fabsf (b - s);
    case GG_BLEND_LIGHTEN: return MAX (b, s);
    case GG_BLEND_DARKEN: return MIN (b, s);
    case GG_BLEND_NORMAL:
    default:
      return s;
  }
}

/* b = b + (blend (b, s) - b) * opacity, in place. */
G_GNUC_UNUSED static inline void
gg_blend (GgBlend mode, gfloat opacity, gfloat b[3], const gfloat s[3])
{
  gfloat f[3];
  if (mode == GG_BLEND_COLOR)
    gg_set_lum (s, gg_lum (b), f);
  else if (mode == GG_BLEND_LUMINOSITY)
    gg_set_lum (b, gg_lum (s), f);
  else
    for (int i = 0; i < 3; i++)
      f[i] = gg_blend1 (mode, b[i], s[i]);
  for (int i = 0; i < 3; i++)
    b[i] = b[i] + (f[i] - b[i]) * opacity;
}

/* The same with alphas, of straight colours; b: the result too. */
G_GNUC_UNUSED static inline void
gg_blend_over (GgBlend mode, gfloat opacity, gfloat b[4], const gfloat s[4])
{
  const gfloat c = opacity * s[3], a = b[3] + c - b[3] * c;
  gfloat f[3] = { b[0], b[1], b[2] };
  if (c <= 0.0f && b[3] > 0.0f)
    return;                     /* nothing of s here: most of a logo's frame */
  if (mode == GG_BLEND_NORMAL)
    memcpy (f, s, sizeof (f));
  else
    gg_blend (mode, 1.0f, f, s);
  for (int i = 0; i < 3; i++)
    b[i] = a > 0.0f ? (c * (s[i] + (f[i] - s[i]) * b[3])
        + (1.0f - c) * b[3] * b[i]) / a : 0.0f;
  b[3] = a;
}

/* A corrector's last steps: its result y over its input x (composite mode),
 * limited by its key (`key`, or the matte when NULL). GLSL twin:
 * gg_finish () */
G_GNUC_UNUSED static inline void
gg_node_finish (const GgNode * n, gboolean matte, const gfloat * key,
    const gfloat x[3],
    gfloat y[3], gfloat px, gfloat py, gfloat ar)
{
  if (n->mode != GG_BLEND_NORMAL) {
    gfloat b[3] = { x[0], x[1], x[2] };
    gg_blend (n->mode, 1.0f, b, y);
    for (int i = 0; i < 3; i++)
      y[i] = b[i];
  }
  if (matte) {
    const gfloat k = key ? *key : gg_matte_at (&n->matte, x, px, py, ar);
    for (int i = 0; i < 3; i++)
      y[i] = x[i] + (y[i] - x[i]) * k;
  }
}

/* ------------------------------------------------------------------ */
/* Node thumbnails ("node-thumbs")                                     */
/* ------------------------------------------------------------------ */

/* With node-thumbs on, the elements render a small picture of the source
 * and of every node on the evaluated path (a node's output; a passthrough
 * node shows its input) into one RGBA atlas and post it on the bus:
 *
 *   element message "gcs-node-thumbs" {
 *     ids          string  entry ids, '\n'-separated: "src", then the nodes
 *                          on the path in the graph's node order
 *     count        int     number of entries (= cells)
 *     columns      int     cells per atlas row (entry i: column i % columns,
 *                          row i / columns)
 *     cell-width   int     node-thumb-width
 *     cell-height  int     cell-width * frame height / width (>= 1)
 *     pts          guint64 the frame's buffer PTS
 *     data         GstBuffer  tightly packed RGBA, (columns * cell-width) x
 *                          (rows * cell-height), top row first
 *   }
 *
 * Rate: a frame whose PTS continues playback (within 200 ms after the last
 * one) at most every 250 ms of wall time; any other frame (a seek, a
 * refresh after a pause, a graph or width change) right away. Nothing at
 * all while the property is off. */
#define GG_THUMB_COLUMNS 8
#define GG_THUMB_MAX_WIDTH 512

typedef struct
{
  GstClockTime last_pts;
  gint64 last_wall;             /* g_get_monotonic_time () */
  guint last_gen;
  gint last_width;
} GgThumbClock;

/* first: the first picture after a seek. While paused only that one is what
 * the user sees; those after it are made ahead, for the queues behind. */
G_GNUC_UNUSED static gboolean
gg_thumbs_due (GgThumbClock * c, GstElement * el, gboolean first,
    GstClockTime pts, guint graph_gen, gint width)
{
  const gboolean paused = GST_STATE (el) < GST_STATE_PLAYING
      && GST_STATE_TARGET (el) < GST_STATE_PLAYING;
  const gint64 now = g_get_monotonic_time ();
  gboolean due;
  if (first || c->last_wall == 0 || graph_gen != c->last_gen || width != c->last_width
      || !GST_CLOCK_TIME_IS_VALID (pts) || !GST_CLOCK_TIME_IS_VALID (c->last_pts))
    due = TRUE;
  else if (paused)
    due = FALSE;
  else if (pts > c->last_pts && pts - c->last_pts <= 200 * GST_MSECOND)
    due = now - c->last_wall >= 250000;     /* playing: <= 4 per second */
  else
    due = pts != c->last_pts;   /* seek / step: right away */
  if (!due) {
    if (GST_CLOCK_TIME_IS_VALID (pts) && pts > c->last_pts)
      c->last_pts = pts;        /* keep tracking playback continuity */
    return FALSE;
  }
  c->last_pts = pts;
  c->last_wall = now;
  c->last_gen = graph_gen;
  c->last_width = width;
  return TRUE;
}

/* The atlas entries of `g`: slot per entry (src first, then the nodes on the
 * path), their '\n'-joined ids. Returns the count. */
G_GNUC_UNUSED static gint
gg_thumb_entries (const GgGraph * g, gint ** slots, gchar ** ids)
{
  GString *s = g_string_new ("src");
  gint n = 1;
  *slots = g_new (gint, g->n_nodes + 1);
  (*slots)[0] = 0;
  for (gint i = 0; g->node_slot && i < g->n_nodes; i++) {
    if (g->node_slot[i] < 0)
      continue;
    (*slots)[n++] = g->node_slot[i];
    g_string_append_c (s, '\n');
    g_string_append (s, g->nodes[i].id);
  }
  *ids = g_string_free (s, FALSE);
  return n;
}

G_GNUC_UNUSED static void
gg_thumb_geometry (gint frame_w, gint frame_h, gint width, gint count,
    gint * cw, gint * ch, gint * cols, gint * rows)
{
  *cw = CLAMP (width, 8, GG_THUMB_MAX_WIDTH);
  *ch = MAX (1, (gint) ((gint64) *cw * frame_h / MAX (frame_w, 1)));
  *cols = MIN (count, GG_THUMB_COLUMNS);
  *rows = (count + *cols - 1) / *cols;
}

/* ---- node input probe (Colour tab qualifier picker / Highlight) ----
 * With "probe-node" set, the element also posts the INPUT picture of that
 * node (the image its qualifier / windows select from - Resolve's picker
 * samples there, not the graded viewer picture), downscaled to "probe-width"
 * (never above the frame width), 8-bit RGBA, as an element message
 *   "gcs-node-probe": node (string), width, height (int), pts (guint64),
 *                     data (GstBuffer, width * height * 4 bytes), key
 *                     (boolean: the node's finished key follows in data as a
 *                     second picture of the same size, r = g = b)
 * on the same cadence as the node thumbnails (a new graph / probe: now,
 * playing: <= 4 per second, a seek / step: now). */
#define GG_PROBE_MAX_WIDTH 2048

/* the slot holding the input of node `id` on the evaluated path, -1 = none;
 * *key: the slot of its key, -1 = none */
G_GNUC_UNUSED static gint
gg_probe_slot (const GgGraph * g, const gchar * id, gint * key)
{
  gint i = id && *id ? gg_find_node (g, id) : -1;
  gint from;
  *key = -1;
  if (i >= 0 && g->nodes[i].key_wanted) {
    *key = g->nodes[i].key_slot;
    return g->nodes[i].img_slot;
  }
  if (i < 0 || !g->node_slot || g->nodes[i].n_ports < 1)
    return -1;
  from = g->nodes[i].from[0];
  if (from == GG_FROM_SRC)
    return 0;
  return from >= 0 ? g->node_slot[from] : -1;
}

G_GNUC_UNUSED static void
gg_probe_geometry (gint frame_w, gint frame_h, gint width, gint * w, gint * h)
{
  *w = CLAMP (MIN (width, frame_w), 8, GG_PROBE_MAX_WIDTH);
  *h = MAX (1, (gint) ((gint64) *w * frame_h / MAX (frame_w, 1)));
}

/* Posts a probe picture (takes ownership of `data`). */
G_GNUC_UNUSED static void
gg_probe_post (GstElement * el, const gchar * node, gint w, gint h,
    gboolean key, GstClockTime pts, GstBuffer * data)
{
  GstStructure *st = gst_structure_new ("gcs-node-probe",
      "node", G_TYPE_STRING, node, "width", G_TYPE_INT, w,
      "height", G_TYPE_INT, h, "pts", G_TYPE_UINT64, (guint64) pts,
      "key", G_TYPE_BOOLEAN, key, "data", GST_TYPE_BUFFER, data, NULL);
  gst_buffer_unref (data);
  gst_element_post_message (el, gst_message_new_element (GST_OBJECT (el), st));
}

/* Posts the atlas (takes ownership of `atlas`). */
G_GNUC_UNUSED static void
gg_thumb_post (GstElement * el, const gchar * ids, gint count, gint cols,
    gint cw, gint ch, GstClockTime pts, GstBuffer * atlas)
{
  GstStructure *st = gst_structure_new ("gcs-node-thumbs",
      "ids", G_TYPE_STRING, ids, "count", G_TYPE_INT, count,
      "columns", G_TYPE_INT, cols, "cell-width", G_TYPE_INT, cw,
      "cell-height", G_TYPE_INT, ch, "pts", G_TYPE_UINT64, (guint64) pts,
      "data", GST_TYPE_BUFFER, atlas, NULL);
  gst_buffer_unref (atlas);
  gst_element_post_message (el, gst_message_new_element (GST_OBJECT (el), st));
}

#endif
