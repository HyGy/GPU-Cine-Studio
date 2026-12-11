#ifndef EFFECTPARAMINFO_H
#define EFFECTPARAMINFO_H

#include <QJsonObject>
#include <QString>
#include <QVariantMap>

// Numeric effect parameters: the slider range the Effect Stack inspector
// offers, the unit, and whether a keyframe curve may drive the parameter.
// The single source of truth for the inspector (EffectInspectorPanel.qml
// reads it through Edit.effectParamRanges() / Edit.nonAnimatableParams())
// and the MCP tools (list_effect_types, set_keyframes range checks).
// Params not listed here (file paths, the curves control-point string) get
// a text field / their own editor and are never keyframed.
namespace EffectParamInfo {

struct Info {
    double from = 0;
    double to = 1;
    bool animatable = true;
    const char *unit = "";          // human-readable, for the AI tools
};

// nullptr when (type, param) is not a known numeric parameter.
const Info *find(const QString &type, const QString &param);

// {"type.param": {from, to}} - the shape EffectInspectorPanel.paramRanges had.
QVariantMap rangesForQml();
// {"type.param": true} for the numeric params a keyframe curve must not drive.
QVariantMap nonAnimatableForQml();
// {param: {min, max, unit, animatable}} of one effect type ({} when none).
QJsonObject paramInfoJson(const QString &type);

} // namespace EffectParamInfo

#endif // EFFECTPARAMINFO_H
