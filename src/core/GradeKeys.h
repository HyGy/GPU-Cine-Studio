#ifndef GRADEKEYS_H
#define GRADEKEYS_H

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

// Keyframes inside a clip's grade entry (ClipEffects.h). Any number of a node's
// params may be {"kf":[{"t","v"[,"hold":true]},...]}: t = the clip's MEDIA time
// (s), linear in between, "hold" = the value stays until the next keyframe
// (Resolve's static keyframe). The engine's side: gstgradegraphcommon.h
// (gg_graph_at); the Colour tab's: src/ui/colour/GradeKeys.js.
namespace GradeKeys {

bool isAnimated(const QJsonValue &v);          // a {"kf":[...]} object
bool hasKeys(const QJsonValue &v);             // anywhere inside
double valueAt(const QJsonValue &v, double t); // of a number or an animated number

// The grade with every animated number replaced by its value at media time t.
QJsonObject at(const QJsonObject &grade, double t);

// One number of a grade by its path "<node id>/<param>": "n1/saturation",
// "n1/qualifier.hue.center", "n1/windows[0].pan", "n1/key.outGain".
// numbers(): path -> value (number or animated) of all of them.
QJsonObject numbers(const QJsonObject &grade);
// "" when written, else why not (no such node, not a number, bad path). A
// member that does not exist yet is made; a window must exist.
QString setNumber(QJsonObject *grade, const QString &path, const QJsonValue &value);

// Structure check of every animated number: "" or the message. The values
// themselves are checked by the callers on low() / high().
QString check(const QJsonObject &grade);
QJsonObject low(const QJsonObject &grade);     // animated -> its smallest value
QJsonObject high(const QJsonObject &grade);    // ... largest

} // namespace GradeKeys

#endif
