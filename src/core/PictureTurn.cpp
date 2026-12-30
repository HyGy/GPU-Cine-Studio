#include "PictureTurn.h"

#include <QHash>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <functional>

#define S(x) QStringLiteral(x)

namespace PictureTurn {

double valueAt(const QVariant &param, double t)
{
    if (param.typeId() != QMetaType::QVariantMap) return param.toDouble();
    const QVariantList k = param.toMap().value(S("kf")).toList();
    if (k.isEmpty()) return 0;
    const auto time = [&](qsizetype i) { return k[i].toMap().value(S("t")).toDouble(); };
    const auto value = [&](qsizetype i) { return k[i].toMap().value(S("v")).toDouble(); };
    if (t <= time(0)) return value(0);
    for (qsizetype i = 1; i < k.size(); ++i)
        if (t <= time(i)) return value(i - 1) + (value(i) - value(i - 1)) * (t - time(i - 1)) / std::max(1e-9, time(i) - time(i - 1));
    return value(k.size() - 1);
}

Matrix times(const Matrix &a, const Matrix &b)
{
    return {a[0] * b[0] + a[1] * b[2], a[0] * b[1] + a[1] * b[3], a[2] * b[0] + a[3] * b[2], a[2] * b[1] + a[3] * b[3]};
}

Matrix inverse(const Matrix &m)
{
    const double d = m[0] * m[3] - m[1] * m[2];
    return {m[3] / d, -m[1] / d, -m[2] / d, m[0] / d};
}

Matrix ofList(const QVariantList &effects, double t, double w, double h)
{
    Matrix m = kNone;
    for (const QVariant &v : effects) {
        const QVariantMap e = v.toMap(), p = e.value(S("params")).toMap();
        const QString type = e.value(S("type")).toString();
        if (!e.value(S("enabled"), true).toBool()) continue;
        if (type == QLatin1String("flip")) {
            m = times(m, {valueAt(p.value(S("horizontal"), true), t) >= 0.5 ? -1.0 : 1.0, 0, 0, valueAt(p.value(S("vertical"), false), t) >= 0.5 ? -1.0 : 1.0});
        } else if (type == QLatin1String("rotate")) {
            const double deg = std::clamp(valueAt(p.value(S("angle"), 0.0), t), -180.0, 180.0), a = deg * M_PI / 180, wh = w / h;
            const double c = std::cos(a), s = std::sin(a);
            const double z = valueAt(p.value(S("fill"), false), t) >= 0.5 ? std::abs(c) + std::abs(s) * std::max(wh, 1 / wh) : 1;
            m = times(m, {c / z, s / z / wh, -s / z * wh, c / z});
        }
    }
    return m;
}

// Does the node work on a part of its input only? Then its Flip and Rotate move no more than that.
static bool partial(const QVariantMap &params)
{
    const auto on = [](const QVariant &v) { return v.toMap().value(S("on")).toBool(); };
    const QVariantMap q = params.value(S("qualifier")).toMap();
    const QString mode = q.value(S("mode"), S("hsl")).toString();
    const QStringList rows = mode == QLatin1String("rgb") ? QStringList{S("red"), S("green"), S("blue")}
                           : mode == QLatin1String("lum") ? QStringList{S("lum")}
                           : mode == QLatin1String("hsl") ? QStringList{S("hue"), S("sat"), S("lum")} : QStringList{};
    for (const QString &r : rows) if (on(q.value(r))) return true;
    if (mode == QLatin1String("3d"))
        for (const QVariant &v : q.value(S("d3")).toMap().value(S("strokes")).toList())
            if (v.toMap().value(S("on"), true).toBool() && !v.toMap().value(S("sub")).toBool()) return true;
    for (const QVariant &v : params.value(S("windows")).toList()) if (on(v)) return true;
    return !params.value(S("objectMask")).toMap().isEmpty() || !params.value(S("key")).toMap().isEmpty();
}

Around ofNode(const QVariantList &effects, const QVariantMap &grade, const QString &node, double t, double w, double h)
{
    Around out;
    const Matrix list = ofList(effects, t, w, h);
    const QVariantList nodes = grade.value(S("nodes")).toList();
    QHash<QString, QVariantMap> byId;
    QHash<QString, QMap<int, QString>> from;            // node -> input -> the node before it
    for (const QVariant &v : nodes) byId.insert(v.toMap().value(S("id")).toString(), v.toMap());
    if (grade.contains(S("links"))) {
        for (const QVariant &v : grade.value(S("links")).toList()) {
            const QVariantMap l = v.toMap();
            from[l.value(S("to")).toString()].insert(l.value(S("port")).toInt(), l.value(S("from")).toString());
        }
    } else {
        QString last = S("src");
        for (const QVariant &v : nodes) { const QString id = v.toMap().value(S("id")).toString(); from[id].insert(0, last); last = id; }
        from[S("out")].insert(0, last);
    }
    QSet<QString> keyed;
    for (const QVariant &v : grade.value(S("keyLinks")).toList()) keyed.insert(v.toMap().value(S("to")).toString());
    const bool on = grade.value(S("enabled"), true).toBool();
    const auto own = [&](const QString &id) {
        const QVariantMap n = byId.value(id), p = n.value(S("params")).toMap();
        if (!on || !n.value(S("enabled"), true).toBool() || p.value(S("fx")).toList().isEmpty() || keyed.contains(id) || partial(p)) return kNone;
        return ofList(p.value(S("fx")).toList(), t, w, h);
    };
    // up from a node's first input to the clip's picture
    QString id = node;
    for (int i = 0; i < 1000; ++i) {
        const QMap<int, QString> f = from.value(id);
        if (f.isEmpty()) break;
        id = f.first();
        if (!byId.contains(id)) break;
        out.before = times(own(id), out.before);
    }
    // down from the end to the node, over the first way that leads there
    QSet<QString> seen;
    const std::function<bool(const QString &, Matrix)> find = [&](const QString &at, Matrix m) {
        for (const QString &f : from.value(at)) {
            if (seen.contains(f) || !byId.contains(f)) continue;
            seen.insert(f);
            const Matrix n = times(own(f), m);
            if (f == node) { out.after = n; return true; }
            if (find(f, n)) return true;
        }
        return false;
    };
    if (!find(S("out"), list)) out.after = list;
    return out;
}

Matrix ofClip(const QVariantList &effects, double t, double w, double h)
{
    for (const QVariant &v : effects)
        if (v.toMap().value(S("type")).toString() == QLatin1String("grade")) return times(ofNode(effects, v.toMap(), S("out"), t, w, h).before, ofList(effects, t, w, h));
    return ofList(effects, t, w, h);
}
}
