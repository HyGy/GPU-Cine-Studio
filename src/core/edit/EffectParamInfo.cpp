#include "EffectParamInfo.h"

#include <QHash>

namespace EffectParamInfo {
namespace {

const QHash<QString, Info> &table()
{
    // Moved here from EffectInspectorPanel.qml's paramRanges/nonAnimatable
    // (same values); see ClipEffects.cpp for what each parameter drives.
    static const QHash<QString, Info> t = {
        {QStringLiteral("colorbalance.brightness"), {-1, 1, true, "videobalance brightness, 0 = unchanged"}},
        {QStringLiteral("colorbalance.contrast"), {0, 2, true, "videobalance contrast factor, 1 = unchanged"}},
        {QStringLiteral("colorbalance.hue"), {-1, 1, true, "videobalance hue shift, 0 = unchanged"}},
        {QStringLiteral("colorbalance.saturation"), {0, 2, true, "videobalance saturation factor, 1 = unchanged"}},
        {QStringLiteral("gamma.gamma"), {0.01, 10, true, "gamma exponent, 1 = unchanged"}},
        {QStringLiteral("lut3d.intensity"), {0, 1, true, "mix of the LUT result, 0..1"}},
        {QStringLiteral("imageoverlay.alpha"), {0, 1, true, "overlay opacity, 0..1"}},
        // frei0r select0r params, 0..1 like Kdenlive's own UI. The
        // "enum-as-float" ones encode a mode selector: interpolating
        // between two modes steps through unrelated modes, so they are
        // never keyframed.
        {QStringLiteral("colorkey.selection-subspace"), {0, 1, false, "mode: 0 = RGB, 0.5 = ABI, 1 = HCI"}},
        {QStringLiteral("colorkey.subspace-shape"), {0, 1, false, "mode: 0 = box, 0.5 = ellipsoid, 1 = diamond"}},
        {QStringLiteral("colorkey.edge-mode"), {0, 1, false, "mode (frei0r enum encoded as 0..1)"}},
        {QStringLiteral("colorkey.operation"), {0, 1, false, "mode (frei0r enum encoded as 0..1)"}},
        {QStringLiteral("colorkey.delta-r---a---hue"), {0, 1, true, "selection tolerance, 0..1"}},
        {QStringLiteral("colorkey.delta-g---b---chroma"), {0, 1, true, "selection tolerance, 0..1"}},
        {QStringLiteral("colorkey.delta-b---i---i"), {0, 1, true, "selection tolerance, 0..1"}},
        {QStringLiteral("colorkey.slope"), {0, 1, true, "edge softness, 0..1"}},
        // Project-pixel coordinates; a pan/zoom rect may exceed the frame.
        {QStringLiteral("transform.fposx"), {-4000, 4000, true, "project pixels (x of the top-left corner)"}},
        {QStringLiteral("transform.fposy"), {-4000, 4000, true, "project pixels (y of the top-left corner)"}},
        {QStringLiteral("transform.fwidth"), {0, 8000, true, "project pixels (0 = untouched placeholder)"}},
        {QStringLiteral("transform.fheight"), {0, 8000, true, "project pixels (0 = untouched placeholder)"}},
        // Durations anchored to the clip's own start/end, not a curve.
        {QStringLiteral("fade.in"), {0, 10, false, "seconds of fade-in from black at the clip start, 0 = none"}},
        {QStringLiteral("fade.out"), {0, 10, false, "seconds of fade-out to black at the clip end, 0 = none"}},
        {QStringLiteral("brightness.brightness"), {0, 1, true, "frei0r brightness, 0.5 = unchanged"}},
        {QStringLiteral("contrast.contrast"), {0, 1, true, "frei0r contrast, 0.5 = unchanged"}},
        // LINEAR amplitude multiplier, not dB (GStreamer "volume").
        {QStringLiteral("volume.volume"), {0, 2, true,
                                           "LINEAR gain, not dB: 1.0 = unity (0 dB), 0.5 = -6 dB, 0.25 = -12 dB, "
                                           "0 = silence, 2.0 = +6 dB (dB = 20*log10(value))"}},
        {QStringLiteral("cleanvoice.strength"), {0, 100, true, "percent of the cleaned sound over the original: 0 = the original, 100 = only the cleaned one"}},
        // The effects a colour node can have too (gstgradefxcommon.h); lengths follow the picture's height
        {QStringLiteral("blur.strength"), {0, 100, true, "0 = none, 10 = soft, 100 = 8 % of the picture's height"}},
        {QStringLiteral("blur.direction"), {-100, 100, true, "-100 = only up and down, 0 = both, 100 = only sideways"}},
        {QStringLiteral("mosaic.size"), {0, 100, true, "size of a square, 100 = a quarter of the picture's height, 0 = none"}},
        {QStringLiteral("sharpen.amount"), {0, 100, true, "0 = none"}},
        {QStringLiteral("sharpen.radius"), {0, 100, true, "width of the edges that get sharper"}},
        {QStringLiteral("sharpen.threshold"), {0, 100, true, "smaller differences (noise) stay as they are"}},
        {QStringLiteral("glow.amount"), {0, 100, true, "0 = none"}},
        {QStringLiteral("glow.threshold"), {0, 100, true, "how bright a part must be to glow"}},
        {QStringLiteral("glow.radius"), {0, 100, true, "how far the light spreads"}},
        {QStringLiteral("vignette.amount"), {-100, 100, true, "darkens (+) or lightens (-) the corners, 0 = none"}},
        {QStringLiteral("vignette.size"), {0, 100, true, "size of the part that stays untouched"}},
        {QStringLiteral("vignette.softness"), {0, 100, true, "width of its edge"}},
        {QStringLiteral("grain.amount"), {0, 100, true, "0 = none"}},
        {QStringLiteral("grain.size"), {0, 100, true, "size of the grains"}},
        {QStringLiteral("grain.colour"), {0, 100, true, "0 = grey grain, 100 = coloured"}},
        {QStringLiteral("crop.left"), {0, 100, true, "% of the picture's width that becomes transparent"}},
        {QStringLiteral("crop.right"), {0, 100, true, "% of the picture's width that becomes transparent"}},
        {QStringLiteral("crop.top"), {0, 100, true, "% of the picture's height that becomes transparent"}},
        {QStringLiteral("crop.bottom"), {0, 100, true, "% of the picture's height that becomes transparent"}},
        {QStringLiteral("crop.softness"), {0, 100, true, "how gradually the cropped edges end"}},
        {QStringLiteral("flip.horizontal"), {0, 1, false, "true / false: left and right change places"}},
        {QStringLiteral("flip.vertical"), {0, 1, false, "true / false: up and down change places"}},
        {QStringLiteral("rotate.angle"), {-180, 180, true, "degrees, clockwise"}},
        {QStringLiteral("rotate.fill"), {0, 1, false, "true / false: the picture is enlarged until no empty corner shows"}},
        {QStringLiteral("curves.intensity"), {0, 1, true, "mix of the curves result, 0..1"}},
    };
    return t;
}

} // namespace

const Info *find(const QString &type, const QString &param)
{
    const auto &t = table();
    const auto it = t.constFind(type + QLatin1Char('.') + param);
    return it == t.constEnd() ? nullptr : &it.value();
}

QVariantMap rangesForQml()
{
    QVariantMap out;
    const auto &t = table();
    for (auto it = t.constBegin(); it != t.constEnd(); ++it)
        out.insert(it.key(), QVariantMap{{QStringLiteral("from"), it->from}, {QStringLiteral("to"), it->to}});
    return out;
}

QVariantMap nonAnimatableForQml()
{
    QVariantMap out;
    const auto &t = table();
    for (auto it = t.constBegin(); it != t.constEnd(); ++it)
        if (!it->animatable) out.insert(it.key(), true);
    return out;
}

QJsonObject paramInfoJson(const QString &type)
{
    QJsonObject out;
    const QString prefix = type + QLatin1Char('.');
    const auto &t = table();
    for (auto it = t.constBegin(); it != t.constEnd(); ++it) {
        if (!it.key().startsWith(prefix)) continue;
        out.insert(it.key().mid(prefix.size()),
                   QJsonObject{{QStringLiteral("min"), it->from},
                               {QStringLiteral("max"), it->to},
                               {QStringLiteral("unit"), QString::fromUtf8(it->unit)},
                               {QStringLiteral("animatable"), it->animatable}});
    }
    return out;
}

} // namespace EffectParamInfo
