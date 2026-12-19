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
 * Not implemented: Resolve's Mid/Detail (local contrast, y += k * (l -
 * blur (l)) weighted towards the midtones). Every op here is per pixel - one
 * texture fetch per input, and the CPU twin streams rows - while Mid/Detail
 * needs a wide (tens of pixels at 1080p, resolution relative so the scaled
 * preview matches the export) blur of the node's input. It would take new op
 * kinds in this plan: a downsample + separable blur (2-4 GPU passes into
 * extra textures, a whole-frame box/gaussian on the CPU with the SAME taps
 * and the same downsampled grid so GL and CPU stay within 2/255), plus the
 * node thumbnails and GLES fallbacks for them - a feature of its own, not a
 * parameter of the one-pass corrector.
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

typedef struct
{
  gchar *id;
  GgNodeType type;
  gboolean enabled;
  gint n_ports;                 /* input ports with a link (max port + 1) */
  gint *from;                   /* per port: node index, GG_FROM_SRC/NONE */

  /* corrector */
  GccGradeConsts k;
  gboolean use_curves;
  guint8 curve_table[CURVE_TABLE_SIZE * 4];
  gfloat *chan;                 /* CPU only, lazily: steps 1-6 for every
                                 * 16-bit input value, 3 x 65536 floats */
  gfloat *ref;                  /* CPU only, lazily: lum-mix reference
                                 * (gcc_grade_ref), 65536 floats */
  gint curve_row;               /* row in the GPU curve texture, -1 = none */

  /* lut3d */
  GccLut3D *lut;                /* NULL = no usable LUT */
  gfloat intensity;

  /* layer */
  GgBlend mode;
  gfloat opacity;
} GgNode;

typedef enum
{
  GG_OP_CORRECTOR, GG_OP_LUT3D, GG_OP_SUM, GG_OP_LAYER
} GgOpKind;

typedef struct
{
  GgOpKind kind;
  gint node;                    /* the node this op belongs to */
  gint n_in;
  gint in[GG_MAX_IN];           /* slots read */
  gfloat w[GG_MAX_IN];          /* GG_OP_SUM weights */
  gint out;                     /* slot written */
  gint key;                     /* reserved: key/matte slot, -1 = none */
} GgOp;

typedef struct
{
  gint refcount;
  gboolean valid;
  gchar *error;                 /* why the graph is invalid */
  GPtrArray *warnings;          /* non-fatal (a LUT that did not load) */

  GgNode *nodes;
  gint n_nodes;
  gint out_from;                /* node index, GG_FROM_SRC or GG_FROM_NONE */

  GgOp *ops;
  gint n_ops;
  gint n_slots;                 /* slot 0 = src */
  gint final_slot;
  gint *last_use;               /* per slot: last op reading it, n_ops =
                                 * the final result, -1 = never read */
  gint n_curve_rows;
  gint *node_slot;              /* per node: the slot holding its output when
                                 * it is on the evaluated path, else -1 */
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
  }
  g_free (g->nodes);
  g_free (g->ops);
  g_free (g->last_use);
  g_free (g->node_slot);
  g_free (g->error);
  if (g->warnings)
    g_ptr_array_unref (g->warnings);
  g_free (g);
}

static gboolean
gg_is_mixer (GgNodeType t)
{
  return t == GG_NODE_PARALLEL || t == GG_NODE_LAYER;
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
        } else if (v->k == GJ_NUM) {
          gcc_grade_set_double_by_name (&p, params->keys[i], v->num);
        }
      }
      gcc_grade_derive (&p, &n->k);
      n->use_curves =
          !gcc_grade_build_curve_table (p.curve_points, n->curve_table);
      gcc_grade_params_clear (&p);
      break;
    }
    case GG_NODE_LUT3D:{
      const GjVal *f = gj_get (params, "lut-file");
      const GjVal *in = gj_get (params, "intensity");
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
      const GjVal *m = gj_get (params, "mode");
      const GjVal *o = gj_get (params, "opacity");
      n->mode = GG_BLEND_NORMAL;
      if (m && m->k == GJ_STR) {
        gboolean known = FALSE;
        for (int i = 0; i < GG_BLEND_N; i++) {
          if (strcmp (m->str, gg_blend_names[i]) == 0) {
            n->mode = (GgBlend) i;
            known = TRUE;
          }
        }
        if (!known)
          g_ptr_array_add (g->warnings, g_strdup_printf ("node %s: unknown "
                  "layer mode '%s', using normal", n->id, m->str));
      }
      n->opacity = 1.0f;
      if (o && o->k == GJ_NUM)
        n->opacity = (gfloat) CLAMP (o->num, 0.0, 1.0);
      break;
    }
    default:
      break;
  }
}

/* --- plan building --- */

typedef struct
{
  GgGraph *g;
  gint *state;                  /* cycle check: 0 new, 1 on stack, 2 done */
  gint *defined;                /* -1 unknown, 0 no, 1 yes */
  gint *slot;                   /* node -> slot, -1 not emitted */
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
    if (gg_is_mixer (n->type)) {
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

static gint
gg_emit_node (GgBuild * b, gint i)
{
  GgNode *n = &b->g->nodes[i];

  if (!gg_is_mixer (n->type)) {
    gint s = gg_emit (b, n->from[0]);
    gboolean pass = !n->enabled || n->type == GG_NODE_UNKNOWN;
    if (n->type == GG_NODE_CORRECTOR && n->k.neutral && !n->use_curves)
      pass = TRUE;
    if (n->type == GG_NODE_LUT3D && (!n->lut || n->intensity <= 0.0f))
      pass = TRUE;
    if (pass)
      return s;
    gint o = gg_new_op (b, n->type == GG_NODE_CORRECTOR ? GG_OP_CORRECTOR :
        GG_OP_LUT3D, i);
    GgOp *op = &g_array_index (b->ops, GgOp, o);
    op->n_in = 1;
    op->in[0] = s;
    return op->out;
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

/* Parses `json` into a graph and builds its plan. Never NULL: an invalid
 * graph has valid = FALSE, error set, no ops (passthrough). */
G_GNUC_UNUSED static GgGraph *
gg_graph_new (const gchar * json)
{
  GgGraph *g = g_new0 (GgGraph, 1);
  GjVal *root = NULL;
  const GjVal *nodes, *links;

  g->refcount = 1;
  g->valid = TRUE;
  g->warnings = g_ptr_array_new_with_free_func (g_free);
  g->out_from = GG_FROM_NONE;

  if (!json || !*json) {
    /* no graph yet (element default): passthrough, not an error */
    g->n_slots = 1;
    g->last_use = g_new0 (gint, 1);
    return g;
  }
  root = gj_parse (json);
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

  g->n_nodes = nodes ? (gint) nodes->n : 0;
  if (g->n_nodes > GG_MAX_NODES) {
    g->n_nodes = 0;
    gg_fail (g, g_strdup ("too many nodes"));
    goto done;
  }
  g->nodes = g_new0 (GgNode, MAX (g->n_nodes, 1));
  for (gint i = 0; i < g->n_nodes; i++) {
    const GjVal *nv = nodes->items[i];
    const GjVal *id = gj_get (nv, "id"), *type = gj_get (nv, "type");
    const GjVal *en = gj_get (nv, "enabled");
    GgNode *n = &g->nodes[i];
    n->curve_row = -1;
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
      if (!gg_is_mixer (tn->type) && p != 0) {
        gg_fail (g, g_strdup_printf ("link %u: node '%s' has one input", li,
                tn->id));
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
  if (!g->valid)
    goto done;

  {
    GgBuild b = { g, NULL, NULL, NULL, NULL };
    gint nn = MAX (g->n_nodes, 1);
    b.state = g_new0 (gint, nn);
    b.defined = g_new (gint, nn);
    b.slot = g_new (gint, nn);
    for (gint i = 0; i < nn; i++)
      b.defined[i] = b.slot[i] = -1;
    for (gint i = 0; i < g->n_nodes && g->valid; i++)
      if (gg_has_cycle_from (&b, i))
        gg_fail (g, g_strdup_printf ("cycle through node '%s'",
                g->nodes[i].id));
    if (g->valid) {
      for (gint i = 0; i < g->n_nodes; i++)
        gg_node_params (g, &g->nodes[i], gj_get (nodes->items[i], "params"));
      b.ops = g_array_new (FALSE, TRUE, sizeof (GgOp));
      g->n_slots = 1;
      g->final_slot = gg_defined (&b, g->out_from) ? gg_emit (&b, g->out_from)
          : 0;
      g->n_ops = b.ops->len;
      g->ops = (GgOp *) g_array_free (b.ops, FALSE);
      g->node_slot = g_new (gint, nn);
      for (gint i = 0; i < nn; i++)
        g->node_slot[i] = i < g->n_nodes ? b.slot[i] : -1;
    }
    g_free (b.state);
    g_free (b.defined);
    g_free (b.slot);
  }

done:
  if (!g->valid) {
    g_free (g->ops);
    g->ops = NULL;
    g->n_ops = 0;
    g->n_slots = 1;
    g->final_slot = 0;
  }
  g->last_use = g_new (gint, MAX (g->n_slots, 1));
  for (gint s = 0; s < g->n_slots; s++)
    g->last_use[s] = -1;
  for (gint o = 0; o < g->n_ops; o++)
    for (gint k = 0; k < g->ops[o].n_in; k++)
      g->last_use[g->ops[o].in[k]] = o;
  g->last_use[g->final_slot] = g->n_ops;
  for (gint o = 0; o < g->n_ops; o++) {
    GgNode *n = &g->nodes[g->ops[o].node];
    if (g->ops[o].kind == GG_OP_CORRECTOR && n->use_curves && n->curve_row < 0)
      n->curve_row = g->n_curve_rows++;
  }
  gj_free (root);
  return g;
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

G_GNUC_UNUSED static gboolean
gg_thumbs_due (GgThumbClock * c, GstClockTime pts, guint graph_gen, gint width)
{
  const gint64 now = g_get_monotonic_time ();
  gboolean due;
  if (c->last_wall == 0 || graph_gen != c->last_gen || width != c->last_width
      || !GST_CLOCK_TIME_IS_VALID (pts) || !GST_CLOCK_TIME_IS_VALID (c->last_pts))
    due = TRUE;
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
