#include "core/CameraList.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonDocument>

#include "core/AppPaths.h"

namespace {
QString fold(const QString &s)          // "Osmo_Action" and "osmo action" are the same
{
    QString out = s.normalized(QString::NormalizationForm_KD).toLower();
    for (QChar &c : out) if (c == QLatin1Char('_')) c = QLatin1Char(' ');
    return out;
}
}

QStringList CameraList::standardFolders()
{
    QStringList l{QCoreApplication::applicationDirPath() + QStringLiteral("/../share/gpu-cine-studio/cameras")};
#ifdef GCS_CAMERAS_DEV_DIR
    if (!QDir(l.first()).exists()) l = QStringList{QStringLiteral(GCS_CAMERAS_DEV_DIR)};
#endif
    return l << AppPaths::dataDir() + QStringLiteral("/cameras");
}

CameraList::CameraList(QObject *parent, const QStringList &folders)
    : QObject(parent), m_folders(folders.isEmpty() ? standardFolders() : folders) {}

void CameraList::read()
{
    if (m_read) return;
    m_read = true;
    QSet<QString> ids;
    for (const QString &folder : std::as_const(m_folders)) {
        const auto files = QDir(folder).entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
        for (const QFileInfo &file : files) {
            QFile f(file.filePath());
            QJsonParseError e;
            const QJsonObject o = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll(), &e).object() : QJsonObject();
            if (o.value(QLatin1String("format")).toInt() != 1) { qWarning() << "CameraList: not read:" << file.filePath(); continue; }
            for (const QJsonValue &v : o.value(QLatin1String("cameras")).toArray()) {
                Camera c;
                c.json = v.toObject();
                const auto str = [&c](const char *k) { return c.json.value(QLatin1String(k)).toString(); };
                const QString id = str("id");
                c.width = c.json.value(QLatin1String("width")).toInt();
                c.height = c.json.value(QLatin1String("height")).toInt();
                if (id.isEmpty() || ids.contains(id) || c.width <= 0 || c.height <= 0) continue;
                ids << id;
                const QString brand = str("brand"), model = str("camera");
                c.name = model.startsWith(brand, Qt::CaseInsensitive) ? model : (brand + QLatin1Char(' ') + model).trimmed();
                QStringList about;
                for (const char *k : {"lens", "mode", "note"}) if (!str(k).isEmpty() && !about.contains(str(k))) about << str(k);
                about << QStringLiteral("%1\u00d7%2").arg(c.width).arg(c.height);
                if (const double fps = c.json.value(QLatin1String("fps")).toDouble(); fps > 0) about << QString::number(fps, 'g', 4) + QStringLiteral(" fps");
                if (const double fov = c.json.value(QLatin1String("fov")).toDouble(); fov > 0) about << QString::number(qRound(fov)) + QStringLiteral("\u00b0 wide");
                if (const double ms = c.json.value(QLatin1String("readout")).toDouble(); ms != 0) about << QStringLiteral("read-out %1 ms").arg(qAbs(ms), 0, 'f', 1);
                c.about = about.join(QStringLiteral(" \u00b7 "));
                c.search = fold(c.name + QLatin1Char(' ') + c.about);
                m_cameras << c;
            }
        }
    }
}

QVariantList CameraList::find(const QString &text, int width, int height)
{
    read();
    const QStringList words = fold(text).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QVariantList same, other;
    for (const Camera &c : std::as_const(m_cameras)) {
        if (width > 0 && height > 0 && qAbs(double(c.width) / c.height - double(width) / height) > 0.02) continue;
        if (!std::all_of(words.begin(), words.end(), [&c](const QString &w) { return c.search.contains(w); })) continue;
        (c.width == width && c.height == height ? same : other)
            << QVariantMap{{QStringLiteral("id"), c.json.value(QLatin1String("id")).toString()}, {QStringLiteral("name"), c.name}, {QStringLiteral("about"), c.about}};
    }
    return same + other;
}

QVariantMap CameraList::camera(const QString &id)
{
    if (id.isEmpty()) return {};
    read();
    for (const Camera &c : std::as_const(m_cameras)) {
        if (c.json.value(QLatin1String("id")).toString() != id) continue;
        QVariantMap m = c.json.toVariantMap();
        m[QStringLiteral("name")] = c.name;
        m[QStringLiteral("about")] = c.about;
        return m;
    }
    return {};
}
