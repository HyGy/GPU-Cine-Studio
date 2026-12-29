#include "GradeKeys.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QStringList>
#include <algorithm>
#include <functional>

namespace GradeKeys {

namespace {

struct Key { double t, v; bool hold; };

QList<Key> keysOf(const QJsonValue &v)
{
    QList<Key> out;
    for (const QJsonValue &k : v.toObject().value(QLatin1String("kf")).toArray()) {
        const QJsonObject o = k.toObject();
        out.append({o.value(QLatin1String("t")).toDouble(), o.value(QLatin1String("v")).toDouble(),
                    o.value(QLatin1String("hold")).toBool()});
    }
    std::stable_sort(out.begin(), out.end(), [](const Key &a, const Key &b) { return a.t < b.t; });
    return out;
}

using Fn = std::function<QJsonValue(const QJsonValue &)>;

// fn(animated number) for each of them. The points of a window stay as they
// are: they are not animated.
QJsonValue mapAnimated(const QJsonValue &v, const Fn &fn)
{
    if (isAnimated(v)) return fn(v);
    if (v.isObject()) {
        QJsonObject o = v.toObject();
        for (auto it = o.begin(); it != o.end(); ++it)
            if ((it.value().isObject() || it.value().isArray()) && it.key() != QLatin1String("points"))
                it.value() = mapAnimated(it.value(), fn);
        return o;
    }
    if (v.isArray()) {
        QJsonArray a = v.toArray();
        for (int i = 0; i < a.size(); ++i) a[i] = mapAnimated(a.at(i), fn);
        return a;
    }
    return v;
}

QJsonObject mapGrade(const QJsonObject &grade, const Fn &fn)
{
    QJsonObject g = grade;
    QJsonArray nodes = g.value(QLatin1String("nodes")).toArray();
    for (int i = 0; i < nodes.size(); ++i) {
        QJsonObject n = nodes.at(i).toObject();
        if (!hasKeys(n.value(QLatin1String("params")))) continue;
        n.insert(QStringLiteral("params"), mapAnimated(n.value(QLatin1String("params")), fn));
        nodes[i] = n;
    }
    if (!nodes.isEmpty()) g.insert(QStringLiteral("nodes"), nodes);
    return g;
}

void collect(const QString &path, const QJsonValue &v, QJsonObject *out)
{
    if (v.isDouble() || isAnimated(v)) {
        out->insert(path, v);
    } else if (v.isObject()) {
        const QJsonObject o = v.toObject();
        for (auto it = o.begin(); it != o.end(); ++it)
            if (it.key() != QLatin1String("points") && it.key() != QLatin1String("strokes") && it.key() != QLatin1String("track"))
                collect(path + (path.endsWith(QLatin1Char('/')) ? QString() : QStringLiteral(".")) + it.key(), it.value(), out);
    } else if (v.isArray()) {
        const QJsonArray a = v.toArray();
        for (int i = 0; i < a.size(); ++i) collect(path + QStringLiteral("[%1]").arg(i), a.at(i), out);
    }
}

// parts: member names, or "[i]" for an array index
QString put(QJsonValue *at, const QStringList &parts, int i, const QJsonValue &value)
{
    if (i == parts.size()) {
        if (!at->isUndefined() && !at->isDouble() && !isAnimated(*at)) return QStringLiteral("is not a number");
        *at = value;
        return {};
    }
    const QString &p = parts.at(i);
    if (p.startsWith(QLatin1Char('['))) {
        QJsonArray a = at->toArray();
        const int k = p.mid(1, p.size() - 2).toInt();
        if (k >= a.size()) return QStringLiteral("has no element %1").arg(p);
        QJsonValue child = a.at(k);
        const QString e = put(&child, parts, i + 1, value);
        if (!e.isEmpty()) return e;
        a[k] = child;
        *at = a;
        return {};
    }
    if (p == QLatin1String("track")) return QStringLiteral("cannot be keyframed: the tracker writes it (track_window); the window's own pan, tilt, size and rotate come on top");
    if (p == QLatin1String("objectMask")) return QStringLiteral("cannot be keyframed (the mask itself follows the object)");
    if (p == QLatin1String("strokes")) return QStringLiteral("cannot be keyframed (the picked colours are constant)");
    if (p == QLatin1String("points")) return QStringLiteral("cannot be keyframed (window points are constant)");
    if (!at->isUndefined() && (!at->isObject() || isAnimated(*at))) return QStringLiteral("is not a number of this node");
    QJsonObject o = at->toObject();
    QJsonValue child = o.contains(p) ? o.value(p) : QJsonValue(QJsonValue::Undefined);
    if (p == QLatin1String("windows") && !child.isArray()) return QStringLiteral("has no windows");
    const QString e = put(&child, parts, i + 1, value);
    if (!e.isEmpty()) return e;
    o.insert(p, child);
    *at = o;
    return {};
}

} // namespace

bool isAnimated(const QJsonValue &v)
{
    return v.isObject() && v.toObject().contains(QLatin1String("kf"));
}

bool hasKeys(const QJsonValue &v)
{
    if (isAnimated(v)) return true;
    if (v.isObject()) {
        const QJsonObject o = v.toObject();
        return std::any_of(o.begin(), o.end(), [](const QJsonValue &x) { return hasKeys(x); });
    }
    if (v.isArray()) {
        const QJsonArray a = v.toArray();
        return std::any_of(a.begin(), a.end(), [](const QJsonValue &x) { return hasKeys(x); });
    }
    return false;
}

double valueAt(const QJsonValue &v, double t)
{
    if (!isAnimated(v)) return v.toDouble();
    const QList<Key> k = keysOf(v);
    if (k.isEmpty()) return 0;
    if (t <= k.first().t) return k.first().v;
    int i = int(k.size()) - 1;
    while (i > 0 && t + 0.0005 < k.at(i).t) --i;          // GJ_ANIM_EPS
    if (i == k.size() - 1 || k.at(i).hold || t <= k.at(i).t) return k.at(i).v;
    return k.at(i).v + (k.at(i + 1).v - k.at(i).v) * ((t - k.at(i).t) / (k.at(i + 1).t - k.at(i).t));
}

QJsonObject at(const QJsonObject &grade, double t)
{
    return mapGrade(grade, [t](const QJsonValue &v) { return QJsonValue(valueAt(v, t)); });
}

QJsonObject numbers(const QJsonObject &grade)
{
    QJsonObject out;
    for (const QJsonValue &nv : grade.value(QLatin1String("nodes")).toArray()) {
        const QJsonObject n = nv.toObject();
        collect(n.value(QLatin1String("id")).toString() + QLatin1Char('/'), n.value(QLatin1String("params")), &out);
    }
    return out;
}

QString setNumber(QJsonObject *grade, const QString &path, const QJsonValue &value)
{
    static const QRegularExpression form(QStringLiteral("^([^/]+)/([A-Za-z0-9-]+(?:\\[\\d{1,3}\\]|\\.[A-Za-z0-9-]+)*)$"));
    const auto m = form.match(path);
    if (!m.hasMatch())
        return QStringLiteral("%1 is not \"<node id>/<parameter>\" (e.g. n1/saturation, n1/qualifier.lum.low, n1/windows[0].pan).").arg(path);
    QStringList parts;
    static const QRegularExpression part(QStringLiteral("\\[\\d+\\]|[^.\\[\\]]+"));
    for (auto it = part.globalMatch(m.captured(2)); it.hasNext();) parts << it.next().captured(0);
    QJsonArray nodes = grade->value(QLatin1String("nodes")).toArray();
    for (int i = 0; i < nodes.size(); ++i) {
        QJsonObject n = nodes.at(i).toObject();
        if (n.value(QLatin1String("id")).toString() != m.captured(1)) continue;
        if (n.value(QLatin1String("locked")).toBool()) return QStringLiteral("Node %1 is locked.").arg(m.captured(1));
        QJsonValue params = n.value(QLatin1String("params")).toObject();
        const QString e = put(&params, parts, 0, value);
        if (!e.isEmpty()) return path + QLatin1Char(' ') + e + QLatin1Char('.');
        n.insert(QStringLiteral("params"), params);
        nodes[i] = n;
        grade->insert(QStringLiteral("nodes"), nodes);
        return {};
    }
    QStringList ids;
    for (const QJsonValue &n : std::as_const(nodes)) ids << n.toObject().value(QLatin1String("id")).toString();
    return QStringLiteral("The grade has no node %1 (its nodes: %2).").arg(m.captured(1), ids.join(QStringLiteral(", ")));
}

QString check(const QJsonObject &grade)
{
    QString bad;
    const QJsonObject all = numbers(grade);
    for (auto it = all.begin(); it != all.end() && bad.isEmpty(); ++it) {
        if (!isAnimated(it.value())) continue;
        const QJsonObject o = it.value().toObject();
        const QJsonValue kv = o.value(QLatin1String("kf"));
        const QJsonArray kf = kv.toArray();
        if (o.size() != 1 || !kv.isArray() || kf.isEmpty())
            bad = QStringLiteral("%1: keyframes are {\"kf\": [{\"t\": s, \"v\": value}, ...]} with at least one entry.").arg(it.key());
        QList<double> times;
        for (const QJsonValue &k : kf) {
            const QJsonObject e = k.toObject();
            for (auto m = e.begin(); m != e.end(); ++m)
                if (m.key() != QLatin1String("t") && m.key() != QLatin1String("v") && m.key() != QLatin1String("hold"))
                    bad = QStringLiteral("%1: unknown keyframe field %2 (known: t, v, hold).").arg(it.key(), m.key());
            if (!e.value(QLatin1String("t")).isDouble() || !e.value(QLatin1String("v")).isDouble()
                || (e.contains(QLatin1String("hold")) && !e.value(QLatin1String("hold")).isBool()))
                bad = QStringLiteral("%1: every keyframe needs t (the clip's media time, s) and v as numbers; hold is true or false.").arg(it.key());
            else if (times.contains(e.value(QLatin1String("t")).toDouble()))
                bad = QStringLiteral("%1: two keyframes at t = %2.").arg(it.key()).arg(e.value(QLatin1String("t")).toDouble());
            times.append(e.value(QLatin1String("t")).toDouble());
        }
    }
    return bad;
}

static QJsonObject extreme(const QJsonObject &grade, bool max)
{
    return mapGrade(grade, [max](const QJsonValue &v) {
        const QList<Key> k = keysOf(v);
        double x = k.isEmpty() ? 0 : k.first().v;
        for (const Key &e : k) x = max ? std::max(x, e.v) : std::min(x, e.v);
        return QJsonValue(x);
    });
}

QJsonObject low(const QJsonObject &grade) { return extreme(grade, false); }
QJsonObject high(const QJsonObject &grade) { return extreme(grade, true); }

} // namespace GradeKeys
