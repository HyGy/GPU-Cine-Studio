#include "SchemaCheck.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QStringList>
#include <cmath>

namespace SchemaCheck {
namespace {

QString typeOf(const QJsonValue &v)
{
    switch (v.type()) {
    case QJsonValue::Null: return QStringLiteral("null");
    case QJsonValue::Bool: return QStringLiteral("boolean");
    case QJsonValue::Double: return QStringLiteral("number");
    case QJsonValue::String: return QStringLiteral("string");
    case QJsonValue::Array: return QStringLiteral("array");
    case QJsonValue::Object: return QStringLiteral("object");
    default: return QStringLiteral("undefined");
    }
}

bool isInteger(const QJsonValue &v)
{
    if (!v.isDouble()) return false;
    const double d = v.toDouble();
    return std::isfinite(d) && std::floor(d) == d;
}

bool matchesType(const QString &t, const QJsonValue &v)
{
    if (t == QLatin1String("integer")) return isInteger(v);
    if (t == QLatin1String("number")) return v.isDouble();
    return typeOf(v) == t;
}

QStringList typesOf(const QJsonObject &schema)
{
    const QJsonValue t = schema.value(QStringLiteral("type"));
    QStringList out;
    if (t.isString()) out << t.toString();
    else if (t.isArray()) for (const QJsonValue &x : t.toArray()) out << x.toString();
    return out;
}

QString name(const QString &path)
{
    return path.isEmpty() ? QStringLiteral("arguments") : path;
}

QString compact(const QJsonValue &v)
{
    if (v.isString()) return v.toString();
    QJsonArray a{v};
    QString s = QString::fromUtf8(QJsonDocument(a).toJson(QJsonDocument::Compact));
    return s.mid(1, s.size() - 2);
}

QString number(double d)
{
    return QString::number(d, 'g', 12);
}

} // namespace

QString validate(const QJsonObject &schema, const QJsonValue &value, const QString &path)
{
    const QStringList types = typesOf(schema);
    if (!types.isEmpty()) {
        bool ok = false;
        for (const QString &t : types) ok = ok || matchesType(t, value);
        if (!ok) {
            QString want = types.join(QStringLiteral(" or "));
            QString msg = QStringLiteral("%1 must be %2%3 (got %4)")
                .arg(name(path),
                     (want.startsWith(QLatin1Char('a')) || want.startsWith(QLatin1Char('i'))
                      || want.startsWith(QLatin1Char('o'))) ? QStringLiteral("an ") : QStringLiteral("a "),
                     want, typeOf(value));
            // The common client mistake: every value sent as a string.
            if (value.isString()) {
                const QString sv = value.toString();
                msg += QStringLiteral(" \"%1\"").arg(sv.left(60));
                if (types.contains(QLatin1String("number")) || types.contains(QLatin1String("integer")))
                    msg += QStringLiteral(" - send the JSON number itself, unquoted (e.g. 1.5, not \"1.5\")");
                else if (types.contains(QLatin1String("boolean")))
                    msg += QStringLiteral(" - send true or false unquoted");
                else if (types.contains(QLatin1String("object")) || types.contains(QLatin1String("array")))
                    msg += QStringLiteral(" - send the JSON %1 itself, not a JSON-encoded string").arg(want);
            } else if (types.contains(QLatin1String("integer")) && value.isDouble()) {
                msg += QStringLiteral(" - a whole number is required");
            }
            return msg;
        }
    }

    const QJsonValue en = schema.value(QStringLiteral("enum"));
    if (en.isArray()) {
        const QJsonArray e = en.toArray();
        if (!e.contains(value)) {
            QStringList opts;
            for (const QJsonValue &x : e) opts << compact(x);
            return QStringLiteral("%1 must be one of: %2 (got %3)")
                .arg(name(path), opts.join(QStringLiteral(", ")), compact(value));
        }
    }

    if (value.isDouble()) {
        const double d = value.toDouble();
        if (schema.contains(QStringLiteral("minimum")) && d < schema.value(QStringLiteral("minimum")).toDouble())
            return QStringLiteral("%1 must be >= %2").arg(name(path), number(schema.value(QStringLiteral("minimum")).toDouble()));
        if (schema.contains(QStringLiteral("maximum")) && d > schema.value(QStringLiteral("maximum")).toDouble())
            return QStringLiteral("%1 must be <= %2").arg(name(path), number(schema.value(QStringLiteral("maximum")).toDouble()));
    }

    if (value.isArray()) {
        const QJsonArray a = value.toArray();
        if (schema.contains(QStringLiteral("minItems")) && a.size() < schema.value(QStringLiteral("minItems")).toInt())
            return QStringLiteral("%1 needs at least %2 item(s)").arg(name(path)).arg(schema.value(QStringLiteral("minItems")).toInt());
        if (schema.contains(QStringLiteral("maxItems")) && a.size() > schema.value(QStringLiteral("maxItems")).toInt())
            return QStringLiteral("%1 takes at most %2 item(s)").arg(name(path)).arg(schema.value(QStringLiteral("maxItems")).toInt());
        const QJsonObject items = schema.value(QStringLiteral("items")).toObject();
        if (!items.isEmpty()) {
            for (int i = 0; i < a.size(); ++i) {
                const QString e = validate(items, a.at(i), QStringLiteral("%1[%2]").arg(name(path)).arg(i));
                if (!e.isEmpty()) return e;
            }
        }
    }

    if (value.isObject()) {
        const QJsonObject o = value.toObject();
        const QJsonObject props = schema.value(QStringLiteral("properties")).toObject();
        for (const QJsonValue &r : schema.value(QStringLiteral("required")).toArray()) {
            if (!o.contains(r.toString()))
                return path.isEmpty() ? QStringLiteral("%1 is required").arg(r.toString())
                                      : QStringLiteral("%1.%2 is required").arg(path, r.toString());
        }
        const bool closed = schema.value(QStringLiteral("additionalProperties")).isBool()
                            && !schema.value(QStringLiteral("additionalProperties")).toBool();
        for (auto it = o.begin(); it != o.end(); ++it) {
            const QString child = path.isEmpty() ? it.key() : path + QLatin1Char('.') + it.key();
            if (!props.contains(it.key())) {
                if (closed) {
                    QStringList valid = props.keys();
                    return QStringLiteral("unknown %1 '%2' (valid: %3)")
                        .arg(path.isEmpty() ? QStringLiteral("argument") : QStringLiteral("key in ") + path, it.key(),
                             valid.isEmpty() ? QStringLiteral("none") : valid.join(QStringLiteral(", ")));
                }
                continue;
            }
            const QString e = validate(props.value(it.key()).toObject(), it.value(), child);
            if (!e.isEmpty()) return e;
        }
    }
    return {};
}

QString checkSubset(const QJsonObject &schema, const QString &path)
{
    static const QSet<QString> allowed = {
        QStringLiteral("type"), QStringLiteral("properties"), QStringLiteral("required"), QStringLiteral("items"),
        QStringLiteral("enum"), QStringLiteral("minimum"), QStringLiteral("maximum"), QStringLiteral("minItems"),
        QStringLiteral("maxItems"), QStringLiteral("description"), QStringLiteral("default"),
        QStringLiteral("additionalProperties"), QStringLiteral("title")};
    static const QSet<QString> types = {QStringLiteral("object"), QStringLiteral("array"), QStringLiteral("string"),
                                        QStringLiteral("number"), QStringLiteral("integer"), QStringLiteral("boolean"),
                                        QStringLiteral("null")};
    for (auto it = schema.begin(); it != schema.end(); ++it) {
        if (!allowed.contains(it.key())) return QStringLiteral("%1: keyword '%2' is not in the subset").arg(path, it.key());
    }
    const QJsonValue t = schema.value(QStringLiteral("type"));
    if (t.isUndefined()) return QStringLiteral("%1: no type").arg(path);
    if (t.isString()) {
        if (!types.contains(t.toString())) return QStringLiteral("%1: unknown type '%2'").arg(path, t.toString());
    } else if (t.isArray()) {
        if (t.toArray().isEmpty()) return QStringLiteral("%1: empty type list").arg(path);
        for (const QJsonValue &x : t.toArray())
            if (!x.isString() || !types.contains(x.toString())) return QStringLiteral("%1: bad type list").arg(path);
    } else {
        return QStringLiteral("%1: type must be a string or an array").arg(path);
    }
    if (schema.contains(QStringLiteral("additionalProperties")) && !schema.value(QStringLiteral("additionalProperties")).isBool())
        return QStringLiteral("%1: additionalProperties must be a boolean").arg(path);
    if (schema.contains(QStringLiteral("enum")) && (!schema.value(QStringLiteral("enum")).isArray()
                                                    || schema.value(QStringLiteral("enum")).toArray().isEmpty()))
        return QStringLiteral("%1: enum must be a non-empty array").arg(path);
    if (schema.contains(QStringLiteral("description")) && !schema.value(QStringLiteral("description")).isString())
        return QStringLiteral("%1: description must be a string").arg(path);
    for (const char *k : {"minimum", "maximum"})
        if (schema.contains(QLatin1String(k)) && !schema.value(QLatin1String(k)).isDouble())
            return QStringLiteral("%1: %2 must be a number").arg(path, QLatin1String(k));
    for (const char *k : {"minItems", "maxItems"})
        if (schema.contains(QLatin1String(k)) && !isInteger(schema.value(QLatin1String(k))))
            return QStringLiteral("%1: %2 must be an integer").arg(path, QLatin1String(k));
    const QJsonValue props = schema.value(QStringLiteral("properties"));
    if (!props.isUndefined()) {
        if (!props.isObject()) return QStringLiteral("%1: properties must be an object").arg(path);
        const QJsonObject p = props.toObject();
        for (auto it = p.begin(); it != p.end(); ++it) {
            if (!it.value().isObject()) return QStringLiteral("%1.%2: not a schema").arg(path, it.key());
            const QString e = checkSubset(it.value().toObject(), path + QLatin1Char('.') + it.key());
            if (!e.isEmpty()) return e;
        }
    }
    const QJsonValue req = schema.value(QStringLiteral("required"));
    if (!req.isUndefined()) {
        if (!req.isArray()) return QStringLiteral("%1: required must be an array").arg(path);
        for (const QJsonValue &r : req.toArray()) {
            if (!r.isString()) return QStringLiteral("%1: required entries must be strings").arg(path);
            if (!props.toObject().contains(r.toString()))
                return QStringLiteral("%1: required '%2' is not in properties").arg(path, r.toString());
        }
    }
    const QJsonValue items = schema.value(QStringLiteral("items"));
    if (!items.isUndefined()) {
        if (!items.isObject()) return QStringLiteral("%1: items must be a schema object").arg(path);
        const QString e = checkSubset(items.toObject(), path + QStringLiteral("[]"));
        if (!e.isEmpty()) return e;
    }
    if (schema.contains(QStringLiteral("default"))) {
        const QString e = validate(QJsonObject{{QStringLiteral("type"), schema.value(QStringLiteral("type"))}},
                                   schema.value(QStringLiteral("default")), path + QStringLiteral(".default"));
        if (!e.isEmpty()) return e;
    }
    return {};
}

} // namespace SchemaCheck
