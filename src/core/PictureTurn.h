#pragma once
#include <QVariantList>
#include <QVariantMap>
#include <array>

// Where Flip and Rotate put the points of a clip's picture (the same as gg_fx_turn () in
// gl/gstgradefxcommon.h). A matrix takes a point's offset from the middle, in fractions of the
// picture's size, y down, from what is shown to where it comes from.
namespace PictureTurn {

using Matrix = std::array<double, 4>;                   // row by row
constexpr Matrix kNone{1, 0, 0, 1};
Matrix times(const Matrix &a, const Matrix &b);
Matrix inverse(const Matrix &m);

// of the Flips and Rotates in the clip's effect list; t: media time (s), w x h: the picture (only its shape counts)
Matrix ofList(const QVariantList &effects, double t, double w, double h);

// For a node of the grade: what comes before it and what comes after it, the effect list too.
struct Around { Matrix before = kNone, after = kNone; };
Around ofNode(const QVariantList &effects, const QVariantMap &grade, const QString &node, double t, double w, double h);
// from the clip's finished picture to the recording
Matrix ofClip(const QVariantList &effects, double t, double w, double h);

// a param of an effect at t: a number or a yes / no, or {kf: [{t, v}]} with straight lines
double valueAt(const QVariant &param, double t);
}
