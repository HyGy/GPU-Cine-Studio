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

// Every monitor has a GL context of its own, and all of them are in the list of Qt's one display. An
// element that is not linked yet (a decoder, the sources of a stack nlecomposition is building) takes the
// first of that list, and a sink puts its own there whenever it starts. So the sources of the timeline
// got the Clip Monitor's context while its mixer had its own. Nothing makes one context wait for the
// other: a picture that was still to be drawn was written over by a later one from the same pool, and
// after a jump the start of playing went back and forth (2026-12-30).

// The context of this qml6glsink is the one that elements of its pipeline find from now on.
void prefer(GstElement *sink);
// The context of this qml6glsink is only for what is linked to it. Once, as soon as the sink is in use.
void keepPrivate(GstElement *sink);
// For tests: how many GL contexts the elements of a pipeline have between them.
int contextsIn(GstElement *pipeline);

} // namespace GlDisplay
