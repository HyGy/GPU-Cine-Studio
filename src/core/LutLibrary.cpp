#include "LutLibrary.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>

#include <algorithm>

namespace {

QString text(const QJsonObject &o, const char *key) { return o.value(QLatin1String(key)).toString(); }
QString pictureOf(const QString &file) { return file.chopped(5) + QLatin1String(".png"); }      // .cube -> .png
QVariantMap failed(const QString &why) { return {{QStringLiteral("ok"), false}, {QStringLiteral("message"), why}}; }

// Letters and digits of any language, - and _; the rest becomes _.
QString safe(const QString &name)
{
    static const QRegularExpression other(QStringLiteral("[^\\p{L}\\p{N}_-]+"));
    QString s = name;
    s.replace(other, QStringLiteral("_"));
    return s.left(60);
}

// Greys and colours, for a LUT that belongs to no picture.
QImage chart()
{
    QImage img(320, 180, QImage::Format_RGBA8888);
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x) {
            const double at = double(x) / (img.width() - 1);
            const QColor c = y < 45 ? QColor::fromRgbF(float(at), float(at), float(at))
                                    : QColor::fromHsvF(float(at * 0.999), float(0.35 + 0.65 * (y - 45) / 135.0), float(1.0 - 0.6 * (y - 45) / 135.0));
            img.setPixelColor(x, y, c);
        }
    return img;
}

} // namespace

int LutLibrary::indexOf(const QString &id) const
{
    for (int i = 0; i < m_items.size(); ++i) if (text(m_items.at(i), "id") == id) return i;
    return -1;
}

QVariantList LutLibrary::luts() const
{
    QVariantList out;
    for (const QJsonObject &o : m_items) {
        QVariantMap m = o.toVariantMap();
        const QString file = m_dir + QLatin1Char('/') + text(o, "file");
        const QString picture = pictureOf(file);
        m.insert(QStringLiteral("missing"), !QFile::exists(file));
        m.insert(QStringLiteral("picture"), QFile::exists(picture) ? QUrl::fromLocalFile(picture).toString(QUrl::FullyEncoded) : QString());
        out << m;
    }
    return out;
}

QVariantMap LutLibrary::byFile(const QString &file) const
{
    for (const QJsonObject &o : m_items) if (text(o, "file") == file) return o.toVariantMap();
    return {};
}

// ---------------------------------------------------------------- project
void LutLibrary::open(const QString &projectDir, const QVariant &saved)
{
    m_items.clear();
    m_deleted.clear();
    m_dir = projectDir;
    m_nextId = 1;
    static const QRegularExpression number(QStringLiteral("^lut(\\d+)$"));
    const QJsonObject all = QJsonObject::fromVariantMap(saved.toMap());
    for (const QJsonValue &v : all.value(QLatin1String("luts")).toArray()) {
        const QJsonObject o = v.toObject();
        const QString file = QDir::cleanPath(text(o, "file"));
        const auto m = number.match(text(o, "id"));
        // only ever below the project's own folder
        if (!m.hasMatch() || indexOf(text(o, "id")) >= 0 || !file.startsWith(QLatin1String("luts/")) || !file.endsWith(QLatin1String(".cube"))) continue;
        m_nextId = std::max(m_nextId, m.captured(1).toInt() + 1);
        m_items << o;
    }
    m_nextId = std::max(m_nextId, all.value(QLatin1String("nextId")).toInt());
    emit changed();
}

QVariantMap LutLibrary::toJson() const
{
    if (m_items.isEmpty()) return {};
    QJsonArray a;
    for (const QJsonObject &o : m_items) a.append(o);
    return QJsonObject{{QStringLiteral("nextId"), m_nextId}, {QStringLiteral("luts"), a}}.toVariantMap();
}

bool LutLibrary::copyTo(const QString &newProjectDir)
{
    bool ok = true;
    if (newProjectDir != m_dir) {
        // the whole folder: undo steps may name LUTs that are no longer in the list
        const QDir from(m_dir);
        QDirIterator it(m_dir + QStringLiteral("/luts"), QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString file = it.next(), to = newProjectDir + QLatin1Char('/') + from.relativeFilePath(file);
            if (QFile::exists(to)) continue;
            if (!QDir().mkpath(QFileInfo(to).path()) || !QFile::copy(file, to)) {
                qWarning() << "LUTs: could not copy" << file << "->" << to;
                ok = false;
            }
        }
        m_deleted.clear();
        m_dir = newProjectDir;
    }
    emit changed();
    return ok;
}

void LutLibrary::projectSaved()
{
    if (m_deleted.isEmpty()) return;
    QByteArray named;
    const QDir dir(m_dir);
    for (const QString &f : dir.entryList({QStringLiteral("*.gpucs*")}, QDir::Files | QDir::Hidden)) {
        QFile file(dir.filePath(f));
        if (!file.open(QIODevice::ReadOnly)) return;     // cannot tell: keep them all
        named += file.readAll();
    }
    QStringList keep;
    for (const QString &rel : std::as_const(m_deleted)) {
        if (named.contains(QFileInfo(rel).fileName().toUtf8())) { keep << rel; continue; }
        QFile::remove(dir.filePath(rel));
        QFile::remove(dir.filePath(pictureOf(rel)));
    }
    m_deleted = keep;
}

// ---------------------------------------------------------------- LUTs
QVariantMap LutLibrary::put(const QByteArray &cube, const AutoLutMath::Lut3 &lut, QString name, const QString &fileStem,
                            QJsonObject info, const QImage &before)
{
    if (m_dir.isEmpty()) return failed(QStringLiteral("Open a project first."));
    const int n = m_nextId;
    const QString base = QStringLiteral("luts/%1/%2").arg(n / 1000, 3, 10, QLatin1Char('0')).arg(fileStem);
    QString rel = base + QLatin1String(".cube");
    for (int i = 2; QFile::exists(m_dir + QLatin1Char('/') + rel); ++i) rel = base + QStringLiteral("_%1.cube").arg(i);
    const QString file = m_dir + QLatin1Char('/') + rel;
    QSaveFile f(file);
    if (!QDir().mkpath(QFileInfo(file).path()) || !f.open(QIODevice::WriteOnly) || f.write(cube) != cube.size() || !f.commit())
        return failed(QStringLiteral("The LUT could not be written: %1").arg(file));
    const QImage small = before.isNull() ? chart() : before.scaled(320, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (!AutoLutMath::apply(lut, small).convertToFormat(QImage::Format_RGB888).save(pictureOf(file), "PNG"))
        qWarning() << "LUTs: no picture for" << file;

    // "DJI_0667 AutoLUT", "DJI_0667 AutoLUT 2", ...
    const auto taken = [this](const QString &s) {
        return std::any_of(m_items.cbegin(), m_items.cend(), [&](const QJsonObject &o) { return text(o, "name") == s; });
    };
    const QString first = name;
    for (int i = 2; taken(name); ++i) name = first + QLatin1Char(' ') + QString::number(i);

    m_nextId = n + 1;
    info.insert(QStringLiteral("id"), QStringLiteral("lut%1").arg(n));
    info.insert(QStringLiteral("name"), name);
    info.insert(QStringLiteral("file"), rel);
    info.insert(QStringLiteral("size"), lut.n);
    info.insert(QStringLiteral("created"), QDateTime::currentDateTime().toString(Qt::ISODate));
    m_items << info;
    emit changed();
    return {{QStringLiteral("ok"), true}, {QStringLiteral("id"), text(info, "id")}, {QStringLiteral("name"), name}, {QStringLiteral("file"), rel}};
}

QVariantMap LutLibrary::add(const AutoLutMath::Lut3 &lut, const QString &clipName, const QString &method,
                            const QString &credit, const QImage &before)
{
    if (lut.isNull()) return failed(QStringLiteral("There is no LUT."));
    static const QRegularExpression suffix(QStringLiteral("\\.[A-Za-z0-9]{2,4}$"));
    QString clip = clipName.trimmed();
    clip.remove(suffix);
    if (clip.isEmpty()) clip = QStringLiteral("Clip");
    const QString name = clip + QLatin1Char(' ') + method;
    const QString stem = safe(clip) + QLatin1Char('_') + safe(method) + QLatin1Char('_')
                       + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    return put(AutoLutMath::toCube(lut, credit.isEmpty() ? name : name + QStringLiteral(" - ") + credit), lut, name, stem,
               {{QStringLiteral("method"), method}, {QStringLiteral("credit"), credit}}, before);
}

QVariantMap LutLibrary::importFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return failed(QStringLiteral("The file cannot be read: %1").arg(path));
    if (f.size() > 600 * 1024 * 1024) return failed(QStringLiteral("The file is too big for a LUT."));
    const QByteArray cube = f.readAll();
    QString why;
    const AutoLutMath::Lut3 lut = AutoLutMath::fromCube(cube, &why);
    if (lut.isNull()) return failed(why);
    const QString name = QFileInfo(path).completeBaseName();
    return put(cube, lut, name, safe(name) + QLatin1Char('_') + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")),
               {{QStringLiteral("method"), QString()}, {QStringLiteral("credit"), QString()}}, QImage());
}

QVariantMap LutLibrary::exportFile(const QString &id, const QString &path) const
{
    const int i = indexOf(id);
    if (i < 0) return failed(QStringLiteral("This LUT is not in the project."));
    QFile from(m_dir + QLatin1Char('/') + text(m_items.at(i), "file"));
    QSaveFile to(path);
    if (!from.open(QIODevice::ReadOnly)) return failed(QStringLiteral("The LUT's file is missing."));
    const QByteArray cube = from.readAll();
    if (!to.open(QIODevice::WriteOnly) || to.write(cube) != cube.size() || !to.commit())
        return failed(QStringLiteral("The file could not be written: %1").arg(path));
    return {{QStringLiteral("ok"), true}};
}

bool LutLibrary::rename(const QString &id, const QString &name)
{
    const int i = indexOf(id);
    const QString n = name.trimmed();
    if (i < 0 || n.isEmpty()) return false;
    if (text(m_items.at(i), "name") == n) return true;
    m_items[i].insert(QStringLiteral("name"), n);
    emit changed();
    return true;
}

bool LutLibrary::remove(const QString &id)
{
    const int i = indexOf(id);
    if (i < 0) return false;
    m_deleted << text(m_items.at(i), "file");
    m_items.removeAt(i);
    emit changed();
    return true;
}
