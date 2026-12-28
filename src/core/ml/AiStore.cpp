#include "AiStore.h"
#include "core/AppPaths.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSaveFile>
#include <algorithm>

namespace AiStore {

QString modelsDir() { return AppPaths::dataDir() + QStringLiteral("/models"); }
QString runtimesDir() { return AppPaths::dataDir() + QStringLiteral("/runtimes"); }
QString lockDir() { return AppPaths::dataDir() + QStringLiteral("/locks"); }

QString folder(const AiEntry &e, bool isRuntime)
{
    return (isRuntime ? runtimesDir() : modelsDir()) + QLatin1Char('/') + e.id + QLatin1Char('/') + e.version;
}

Installed read(const AiEntry &e, const QString &folder)
{
    Installed r;
    QFile f(folder + QStringLiteral("/installed.json"));
    if (!f.open(QIODevice::ReadOnly)) return r;
    const QJsonObject o = QJsonDocument::fromJson(f.read(1024 * 1024)).object();
    if (o.value(QLatin1String("id")).toString() != e.id || o.value(QLatin1String("version")).toString() != e.version)
        return r;
    for (const QJsonValue &v : o.value(QLatin1String("damaged")).toArray()) r.damaged << v.toString();
    for (const QJsonValue &v : o.value(QLatin1String("files")).toArray()) {
        const QJsonObject one = v.toObject();
        AiFile file;
        file.name = one.value(QLatin1String("name")).toString();
        file.size = one.value(QLatin1String("size")).toInteger();
        file.sha256 = one.value(QLatin1String("sha256")).toString();
        r.files << file;
        const QFileInfo fi(folder + QLatin1Char('/') + file.name);
        if ((!fi.isFile() || fi.size() != file.size) && !r.damaged.contains(file.name)) r.damaged << file.name;
    }
    // A newer program may want one more file of the same model: like a download that
    // is not finished, only that file is fetched. (A runtime's files are archives.)
    if (e.take.isEmpty())
        for (const AiFile &want : e.files)
            if (std::none_of(r.files.begin(), r.files.end(), [&want](const AiFile &f) { return f.name == want.name; })) return {};
    r.state = r.damaged.isEmpty() && !r.files.isEmpty() ? Installed::Ready : Installed::Damaged;
    return r;
}

bool write(const AiEntry &e, const QString &folder, const Installed &what)
{
    QJsonArray files;
    for (const AiFile &f : what.files)
        files.append(QJsonObject{{QStringLiteral("name"), f.name}, {QStringLiteral("size"), f.size},
                                 {QStringLiteral("sha256"), f.sha256}});
    QJsonObject o{{QStringLiteral("id"), e.id}, {QStringLiteral("version"), e.version}, {QStringLiteral("files"), files}};
    if (!what.damaged.isEmpty()) o[QStringLiteral("damaged")] = QJsonArray::fromStringList(what.damaged);
    QSaveFile out(folder + QStringLiteral("/installed.json"));
    if (!out.open(QIODevice::WriteOnly)) return false;
    out.write(QJsonDocument(o).toJson());
    return out.commit();
}

qint64 bytesIn(const QString &folder)
{
    qint64 n = 0;
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) { it.next(); n += it.fileInfo().size(); }
    return n;
}

void removeFolder(const QString &folder)
{
    QDir(folder).removeRecursively();
    const QFileInfo fi(folder);
    fi.dir().rmdir(fi.dir().path());    // only when empty
}

QString sizeText(qint64 bytes) { return QLocale::c().formattedDataSize(bytes, 1, QLocale::DataSizeSIFormat); }
}
