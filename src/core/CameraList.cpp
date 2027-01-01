#include "core/CameraList.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QPointer>
#include <QThreadPool>
#include <QtEndian>

#include "core/AppPaths.h"

namespace {
QString fold(const QString &s)          // "Osmo_Action" and "osmo action" are the same
{
    QString out = s.normalized(QString::NormalizationForm_KD).toLower();
    for (QChar &c : out) if (c == QLatin1Char('_')) c = QLatin1Char(' ');
    return out;
}

// What a model is compared by: "DJI OsmoAction4", "Osmo Action 4" and "Action 4" are one; the first Osmo
// Action is both "Osmo Action" and "Action 1".
QString modelKey(const QString &brand, const QString &model)
{
    QString k;
    for (const QChar c : fold(model)) if (c.isLetterOrNumber() || c == QLatin1Char('+')) k += c;
    QString b;
    for (const QChar c : fold(brand)) if (c.isLetterOrNumber()) b += c;
    if (!b.isEmpty() && k.startsWith(b)) k.remove(0, b.size());
    if (k.startsWith(QLatin1String("osmo")) && k.size() > 4) k.remove(0, 4);
    if (k == QLatin1String("action")) k += QLatin1Char('1');
    return k;
}

struct Box { QByteArray type; qint64 from = 0, to = 0; };         // what is in it
QList<Box> boxes(QFile &f, qint64 from, qint64 to)
{
    QList<Box> out;
    while (from + 8 <= to && out.size() < 200) {
        if (!f.seek(from)) break;
        const QByteArray h = f.read(16);
        if (h.size() < 8) break;
        qint64 n = qFromBigEndian<quint32>(h.constData()), head = 8;
        if (n == 1 && h.size() == 16) { n = qFromBigEndian<qint64>(h.constData() + 8); head = 16; }
        if (n == 0) n = to - from;
        if (n < head || n > to - from) break;
        out << Box{h.mid(4, 4), from + head, from + n};
        from += n;
    }
    return out;
}
QByteArray some(QFile &f, const Box &b, qint64 most = 4096) { return f.seek(b.from) ? f.read(qMin(most, b.to - b.from)) : QByteArray(); }
QString text(QByteArray t)
{
    const int end = t.indexOf('\0');
    return QString::fromUtf8(end < 0 ? t : t.left(end)).trimmed();
}
}

QString CameraList::readModel(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QString make, model, encoder;
    const auto value = [&f](const Box &item) {              // of an entry of "ilst"
        for (const Box &d : boxes(f, item.from, item.to)) if (d.type == "data") return text(some(f, d).mid(8));
        return QString();
    };
    const auto meta = [&](const Box &m) {
        const QByteArray start = some(f, m, 8);             // (QuickTime's has no version before its boxes)
        QStringList keys;
        for (const Box &b : boxes(f, start.mid(4, 4) == "hdlr" ? m.from : m.from + 4, m.to)) {
            if (b.type == "keys") {
                const QByteArray all = some(f, b, 65536);
                for (int at = 8; at + 8 <= all.size();) {
                    const quint32 n = qFromBigEndian<quint32>(all.constData() + at);
                    if (n < 8 || n > quint32(all.size() - at)) break;
                    keys << QString::fromUtf8(all.mid(at + 8, int(n) - 8)).toLower();
                    at += int(n);
                }
            } else if (b.type == "ilst") {
                for (const Box &i : boxes(f, b.from, b.to)) {
                    if (i.type == "\251too") encoder = value(i);
                    const quint32 n = qFromBigEndian<quint32>(i.type.constData());
                    const QString key = n >= 1 && n <= quint32(keys.size()) ? keys.at(int(n) - 1) : QString();
                    if (key == QLatin1String("model") || key.endsWith(QLatin1String(".model"))) model = value(i);
                    if (key == QLatin1String("make") || key.endsWith(QLatin1String(".make")) || key.endsWith(QLatin1String(".manufacturer"))) make = value(i);
                }
            }
        }
    };
    for (const Box &top : boxes(f, 0, f.size())) {
        if (top.type != "moov") continue;
        for (const Box &b : boxes(f, top.from, top.to)) {
            if (b.type == "meta") meta(b);
            if (b.type != "udta") continue;
            for (const Box &u : boxes(f, b.from, b.to)) {
                if (u.type == "meta") meta(u);
                // (QuickTime's texts have their length and language before them, DJI's own do not)
                else if (u.type == "\251mod" || u.type == "\251mdl" || u.type == "\251mak") {
                    const QByteArray t = some(f, u, 256);
                    const bool sized = t.size() > 4 && qFromBigEndian<quint16>(t.constData()) == t.size() - 4;
                    (u.type == "\251mak" ? make : model) = text(sized ? t.mid(4) : t);
                }
            }
        }
        break;
    }
    if (model.isEmpty() && encoder.startsWith(QLatin1String("DJI "))) model = encoder;      // their newer cameras
    return model.isEmpty() || make.isEmpty() || model.startsWith(make, Qt::CaseInsensitive) ? model : make + QLatin1Char(' ') + model;
}

QString CameraList::modelOf(const QString &path)
{
    if (path.isEmpty()) return {};
    const auto known = m_models.constFind(path);
    if (known != m_models.constEnd()) return *known;
    m_models.insert(path, QString());
    QPointer<CameraList> self(this);
    QThreadPool::globalInstance()->start([self, path]() {       // the disk may be asleep or gone
        const QString model = readModel(path);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, path, model]() {
            if (!self) return;
            self->m_models.insert(path, model);
            if (!model.isEmpty()) emit self->modelRead(path);
        }, Qt::QueuedConnection);
    });
    return {};
}

QVariantMap CameraList::match(const QString &model, int width, int height, double fps)
{
    if (model.isEmpty() || width <= 0 || height <= 0) return {};
    read();
    QHash<QString, QString> keys;                           // brand -> the model as its cameras are compared
    QList<std::pair<double, const Camera *>> best;          // the field of view
    int bestPoints = -1;
    for (const Camera &c : std::as_const(m_cameras)) {
        if (c.model.isEmpty() || qAbs(double(c.width) / c.height - double(width) / height) > 0.02) continue;
        const QString brand = c.json.value(QLatin1String("brand")).toString();
        if (!keys.contains(brand)) keys.insert(brand, modelKey(brand, model));
        if (keys.value(brand) != c.model) continue;
        const double fov = c.json.value(QLatin1String("fov")).toDouble();
        if (fov <= 0) continue;
        const int points = (c.width == width && c.height == height ? 2 : 0) + (qAbs(c.json.value(QLatin1String("fps")).toDouble() - fps) < 0.1 ? 1 : 0);
        if (points > bestPoints) { best.clear(); bestPoints = points; }
        if (points == bestPoints) best << std::make_pair(fov, &c);
    }
    if (best.isEmpty()) return {};
    std::sort(best.begin(), best.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    return camera(best.at(best.size() / 2).second->json.value(QLatin1String("id")).toString());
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
                c.model = modelKey(brand, model);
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
