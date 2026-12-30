#include "ObjectFile.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

namespace {
QString idOf(const QJsonValue &o) { return o.toObject().value(QLatin1String("id")).toString(); }

bool has(const QJsonArray &l, const QString &id)
{
    for (const QJsonValue &o : l) if (idOf(o) == id) return true;
    return false;
}

// false: there is a file, but not one of these
bool load(const QString &path, QJsonObject *root)
{
    QFile f(path);
    if (!f.exists()) return true;
    if (!f.open(QIODevice::ReadOnly)) return false;
    *root = QJsonDocument::fromJson(f.readAll()).object();
    return root->value(QLatin1String("objects")).isArray();
}
}

QString ObjectFile::path(const QString &dir) { return dir.isEmpty() ? QString() : dir + QStringLiteral("/masks/objects.json"); }

QJsonArray ObjectFile::read(const QString &dir, const QJsonArray &inProject, bool own, QString *problem)
{
    QJsonObject root;
    const QString file = path(dir);
    if (!dir.isEmpty() && !load(file, &root)) {
        root = {};
        if (own) {
            const QString aside = QStringLiteral("objects-damaged-") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")) + QStringLiteral(".json");
            const bool moved = QFile::rename(file, QFileInfo(file).path() + QLatin1Char('/') + aside);
            qWarning().noquote() << "ObjectFile: cannot read" << file << (moved ? "- kept as " + aside : QString());
            if (problem) *problem = QStringLiteral("The list of the objects (masks/objects.json) cannot be read.") + (moved ? QStringLiteral(" It was kept as masks/%1.").arg(aside) : QString())
                                    + QStringLiteral(" The masks are still there: Bring Back makes objects of them.");
        }
    }
    QJsonArray out = root.value(QLatin1String("objects")).toArray();
    for (const QJsonValue &o : inProject) if (!idOf(o).isEmpty() && !has(out, idOf(o))) out << o;
    const QJsonObject t = root.value(QLatin1String("tracking")).toObject();
    const QString mask = t.value(QLatin1String("file")).toString();
    if (own && !mask.isEmpty() && QFileInfo::exists(dir + QLatin1Char('/') + mask))
        for (int i = 0; i < out.size(); ++i) {
            QJsonObject o = out[i].toObject();
            if (idOf(o) != t.value(QLatin1String("id")).toString() || o.value(QLatin1String("media")) != t.value(QLatin1String("media"))) continue;
            QJsonArray layers = o.value(QLatin1String("layers")).toArray();
            bool there = false;
            for (const QJsonValue &l : std::as_const(layers)) there = there || l.toObject().value(QLatin1String("file")).toString() == mask;
            if (there) continue;
            layers << QJsonObject{{QStringLiteral("file"), mask}};
            o[QLatin1String("layers")] = layers;
            out[i] = o;
            qInfo().noquote() << "ObjectFile: the program ended while an object was tracked, taken as far as it got:" << mask;
        }
    return out;
}

QString ObjectFile::write(const QString &dir, const QJsonArray &objects, const QJsonObject &tracking, QSet<QString> *seen)
{
    const QString file = path(dir);
    if (file.isEmpty()) return {};
    QJsonObject was;
    load(file, &was);
    QJsonArray all = objects;
    for (const QJsonValue &o : objects) seen->insert(idOf(o));
    for (const QJsonValue &o : was.value(QLatin1String("objects")).toArray()) if (!seen->contains(idOf(o))) all << o;
    if (all.isEmpty() && !QFile::exists(file)) return {};
    QJsonObject root{{QStringLiteral("version"), 1}, {QStringLiteral("objects"), all}};
    if (!tracking.isEmpty()) root[QLatin1String("tracking")] = tracking;
    QDir().mkpath(QFileInfo(file).path());
    QSaveFile f(file);
    const QByteArray text = QJsonDocument(root).toJson();
    if (f.open(QIODevice::WriteOnly) && f.write(text) == text.size() && f.commit()) return {};
    qWarning().noquote() << "ObjectFile: cannot write" << file << f.errorString();
    return QStringLiteral("The objects cannot be saved in the project's folder: ") + f.errorString();
}
