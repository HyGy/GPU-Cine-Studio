#include "LinkedProxies.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

namespace {
int heightOf(const QString &variant) { return variant.section(QLatin1Char('@'), 0, 0).section(QLatin1Char('x'), 1).toInt(); }
} // namespace

bool LinkedProxies::set(const QStringList &projectFiles, const QVariantMap &sources)
{
    QStringList dirs;
    for (const QString &f : projectFiles) {
        const QString d = QFileInfo(f).absolutePath();
        if (!dirs.contains(d)) dirs << d;
    }
    QHash<QString, QString> map;
    for (auto it = sources.constBegin(); it != sources.constEnd(); ++it) map.insert(it.key(), it.value().toString());
    if (dirs == m_dirs && map == m_sources) return false;
    m_dirs = dirs;
    m_sources = map;
    return true;
}

QHash<QString, QHash<QString, QString>> LinkedProxies::read() const
{
    QHash<QString, QHash<QString, QString>> out;
    if (m_sources.isEmpty()) return out;
    QMultiHash<QString, QString> usedAs;
    for (auto it = m_sources.constBegin(); it != m_sources.constEnd(); ++it) usedAs.insert(it.value(), it.key());
    for (const QString &dir : m_dirs) {
        const QString cache = dir + QStringLiteral("/.cache/");
        QFile f(cache + QStringLiteral("cache_registry.json"));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonObject items = QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("items")).toObject();
        for (const QJsonValue &v : items) {
            const QJsonObject item = v.toObject(), proxies = item.value(QStringLiteral("proxies")).toObject();
            for (const QString &source : usedAs.values(item.value(QStringLiteral("sourcePath")).toString())) {
                const QFileInfo file(source);
                // made from another version of the file
                if (!file.exists() || file.size() != item.value(QStringLiteral("sourceSize")).toVariant().toLongLong()) continue;
                for (auto p = proxies.constBegin(); p != proxies.constEnd(); ++p) {
                    const QJsonObject a = p.value().toObject();
                    const QString path = cache + a.value(QStringLiteral("path")).toString();
                    if (heightOf(p.key()) > 0 && a.value(QStringLiteral("status")).toString() == QLatin1String("ready")
                        && !out.value(source).contains(p.key()) && QFileInfo(path).isFile())
                        out[source].insert(p.key(), path);
                }
            }
        }
    }
    return out;
}

QHash<QString, QString> LinkedProxies::forVariant(const QString &variant) const
{
    QHash<QString, QString> out;
    const auto all = read();
    const int want = heightOf(variant);
    for (auto it = all.constBegin(); it != all.constEnd(); ++it) {
        QStringList sets = it.value().keys();
        sets.sort();                        // the same one every time
        QString best;
        for (const QString &s : std::as_const(sets)) {
            if (s == variant) { best = s; break; }
            if (best.isEmpty() || qAbs(heightOf(s) - want) < qAbs(heightOf(best) - want)) best = s;
        }
        out.insert(it.key(), it.value().value(best));
    }
    return out;
}

QStringList LinkedProxies::variants() const
{
    QStringList out;
    const auto all = read();
    for (const auto &sets : all)
        for (auto it = sets.constBegin(); it != sets.constEnd(); ++it)
            if (!out.contains(it.key())) out << it.key();
    out.sort();
    return out;
}
