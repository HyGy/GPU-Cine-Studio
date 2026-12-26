#pragma once
#include <gst/gst.h>

// One GstGLDisplay for a whole pipeline.
//
// A GL element without a display asks its neighbours, then its parents (a
// NEED_CONTEXT message). nlecomposition throws away every message of its
// children while it takes its old stack down (nlecomposition.c,
// tearing_down_stack), and a timeline inside a timeline builds its own stack in
// just that moment: the question is lost, the element makes a display of its
// own, and with it a GL context that shares nothing with the monitor's. Buffers
// between the two then went through system memory, and into a pool offered by
// the other side as a black picture (2026-12-27).
//
// So nobody has to ask: the display is given to the pipeline, whose bins hand
// it to everything they hold and to everything added later.
namespace GlDisplay {

// The display in a HAVE_CONTEXT message of qml6glsink (which has Qt's), or null. Owned by the caller.
GstContext *fromSinkMessage(GstMessage *message);

// Gives the pipeline a display of its own (a render). Before its first state change.
void giveOwn(GstElement *pipeline);

} // namespace GlDisplay
