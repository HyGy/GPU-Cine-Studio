#include "SharedStorage.h"
#include "AppPaths.h"
#include "RunLog.h"
#include "ai/McpCommon.h"
#include "ml/AiModels.h"
#include "ml/AiStore.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QHash>
#include <QPointer>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QThread>

namespace {
struct Size { qint64 bytes = 0, files = 0; void add(const Size &o) { bytes += o.bytes; files += o.files; } };

Size sizeOf(const QString &path)            // a file or a folder; links are not followed
{
    Size s;
    const QFileInfo top(path);
    if (top.isSymLink() || !top.exists()) return s;
    if (!top.isDir()) return {top.size(), 1};
    QDirIterator it(path, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        s.add({it.fileInfo().isSymLink() ? 0 : it.fileInfo().size(), 1});
    }
    return s;
}
QStringList foldersIn(const QString &path) { return QDir(path).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name); }

QString cacheRoot() { return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/gpu-cine-studio"); }
// Qt's prepared QML files (<cache>/<organization>/<application>/qmlcache, older: <cache>/qmlcache)
QStringList qmlCaches() { return {cacheRoot() + QStringLiteral("/gpu-cine-studio/qmlcache"), cacheRoot() + QStringLiteral("/qmlcache")}; }
QStringList logs() { return {AppPaths::configDir() + QStringLiteral("/operation_log.txt"), AppPaths::configDir() + QStringLiteral("/operation_log.txt.1")}; }
QStringList reports()
{
    const QDir d(AppPaths::configDir());
    QStringList l;
    for (const QString &n : d.entryList({QStringLiteral("hang-*.txt"), QStringLiteral("crash.log")}, QDir::Files | QDir::NoSymLinks)) l << d.filePath(n);
    return l;
}

QVariantMap entry(const char *kind, const QString &label, const QString &path, const Size &s, bool deletable, const QVariantList &kids = {}, bool busy = false)
{
    return {{QStringLiteral("kind"), QLatin1String(kind)}, {QStringLiteral("label"), label}, {QStringLiteral("path"), path}, {QStringLiteral("bytes"), double(s.bytes)}, {QStringLiteral("files"), double(s.files)},
            {QStringLiteral("deletable"), deletable}, {QStringLiteral("busy"), busy}, {QStringLiteral("children"), kids}};
}
// Files listed one by one, only to see.
QVariantMap fileList(const char *kind, const QString &label, const QString &dir, const QStringList &names, const QHash<QString, QString> &details = {})
{
    Size all;
    QVariantList kids;
    for (const QString &n : names) {
        const Size s = sizeOf(dir + QLatin1Char('/') + n);
        all.add(s);
        QString detail;
        for (auto it = details.begin(); it != details.end(); ++it) if (n.endsWith(it.key())) detail = it.value();
        kids << QVariantMap{{QStringLiteral("key"), n}, {QStringLiteral("label"), n}, {QStringLiteral("detail"), detail},
                            {QStringLiteral("bytes"), double(s.bytes)}, {QStringLiteral("files"), double(s.files)}, {QStringLiteral("deletable"), false}};
    }
    return entry(kind, label, dir, all, false, kids);
}
// Qt's folders under an earlier spelling of the program's name.
QStringList oldCaches()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    QStringList l;
    for (const QString &n : QDir(base).entryList({QStringLiteral("GPU-Cine*-Studio")}, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::CaseSensitive)) l << base + QLatin1Char('/') + n;
    return l;
}
Size sum(const QStringList &paths) { Size s; for (const QString &p : paths) s.add(sizeOf(p)); return s; }

QVariantMap folders(const char *kind, const QString &label, const QString &dir, const QHash<QString, QString> &names, bool deletable)
{
    Size all;
    QVariantList kids;
    for (const QString &id : foldersIn(dir)) {
        const Size s = sizeOf(dir + QLatin1Char('/') + id);
        all.add(s);
        kids << QVariantMap{{QStringLiteral("key"), id}, {QStringLiteral("label"), names.value(id, id)}, {QStringLiteral("detail"), QString()},
                            {QStringLiteral("bytes"), double(s.bytes)}, {QStringLiteral("files"), double(s.files)}, {QStringLiteral("deletable"), deletable}};
    }
    return entry(kind, label, dir, all, deletable, kids);
}
}

SharedStorage::SharedStorage(AiModels *models, QObject *parent) : QObject(parent), m_models(models) {}

QString SharedStorage::folder() const { return AppPaths::dataDir(); }

void SharedStorage::refresh()
{
    if (m_busy) { m_again = true; return; }
    m_busy = true;
    emit changed();
    QHash<QString, QString> names;
    for (const QVariant &v : m_models->models())
        if (const auto *it = v.value<AiModelItem *>()) names.insert(it->modelId(), it->info().value(QStringLiteral("name")).toString());
    QPointer<SharedStorage> self(this);
    QThread *t = QThread::create([self, names]() {
        const Size plugins = sizeOf(cacheRoot());
        const Size qml = sum(qmlCaches());
        const QDir config(AppPaths::configDir());
        QStringList settings;
        for (const QString &n : config.entryList(QDir::Files | QDir::Hidden | QDir::NoSymLinks))
            if (!logs().contains(config.filePath(n)) && !reports().contains(config.filePath(n))) settings << n;
        QVariantList l{
            folders("models", QStringLiteral("AI models"), AiStore::modelsDir(), names, true),
            folders("runtimes", QStringLiteral("What runs the AI models"), AiStore::runtimesDir(), {}, false),
            entry("qml", QStringLiteral("Prepared user interface"), cacheRoot() + QStringLiteral("/gpu-cine-studio/qmlcache"), qml, true),
            entry("plugins", QStringLiteral("Media plugin lists (AppImage, .deb)"), cacheRoot(), {qMax<qint64>(0, plugins.bytes - qml.bytes), qMax<qint64>(0, plugins.files - qml.files)}, false),
            entry("programlog", QStringLiteral("Messages of the program (last 10 starts)"), RunLog::folder(), sizeOf(RunLog::folder()), true),
            entry("log", QStringLiteral("Action log"), logs().first(), sum(logs()), true),
            entry("reports", QStringLiteral("Crash and freeze reports"), config.path(), sum(reports()), true),
            fileList("settings", QStringLiteral("Settings"), config.path(), settings),
            entry("locks", QStringLiteral("Download locks"), AiStore::lockDir(), sizeOf(AiStore::lockDir()), false),
            entry("running", QStringLiteral("Running windows (AI control)"), Mcp::runtimeDir(), sizeOf(Mcp::runtimeDir()), false)};
        const QStringList old = oldCaches();
        if (!old.isEmpty()) l << entry("old", QStringLiteral("Left from an earlier name of the program"), QFileInfo(old.first()).path(), sum(old), true);
        const double free = double(QStorageInfo(QFileInfo::exists(AppPaths::dataDir()) ? AppPaths::dataDir() : QDir::homePath()).bytesAvailable());
        if (!self) return;
        QMetaObject::invokeMethod(self.data(), [self, l, free]() {
            if (!self) return;
            self->m_busy = false;
            self->m_usage = l;
            self->m_free = free;
            emit self->changed();
            if (self->m_again) { self->m_again = false; self->refresh(); }
        }, Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    t->start();
}

QVariantList SharedStorage::projectUsage(const QString &dir) const
{
    if (dir.isEmpty() || !QFileInfo(dir).isDir()) return {};
    const auto one = [&dir](const char *kind, const char *label, const QString &sub) {
        const QString p = dir + QLatin1Char('/') + sub;
        return entry(kind, QLatin1String(label), p, sizeOf(p), false);
    };
    QVariantList l{
        one("stills", "Stills", QStringLiteral("stills")),
        one("luts", "LUTs", QStringLiteral("luts")),
        one("stabilised", "Stabilised recordings (versions, calculated movements)", QStringLiteral("stabilised")),
        fileList("project", QStringLiteral("Project files"), dir,
                 QDir(dir).entryList({QStringLiteral("*.gpucs"), QStringLiteral("*.gpucs.bak"), QStringLiteral("*.gpucs.autosave"), QStringLiteral("*.gpucs.autosave.corrupt")},
                                     QDir::Files | QDir::Hidden, QDir::Name),
                 {{QStringLiteral(".bak"), QStringLiteral("as it was before the last save")}, {QStringLiteral(".autosave"), QStringLiteral("recovery copy")},
                  {QStringLiteral(".corrupt"), QStringLiteral("unreadable recovery copy")}})};
    if (QFileInfo::exists(dir + QStringLiteral("/.import"))) l << one("import", "Import report (Kdenlive)", QStringLiteral(".import"));
    return l;
}

bool SharedStorage::empty(const QString &kind, const QString &key)
{
    bool ok = true;
    const auto remove = [&ok](const QStringList &files) { for (const QString &f : files) if (QFileInfo::exists(f)) ok = QFile::remove(f) && ok; };
    if (kind == QLatin1String("models")) {
        const QStringList there = foldersIn(AiStore::modelsDir());
        if (!key.isEmpty() && !there.contains(key)) return false;
        for (const QString &id : key.isEmpty() ? there : QStringList{key}) {
            if (m_models->item(id)) m_models->remove(id);           // (also what ran it, unless another one needs it)
            else ok = QDir(AiStore::modelsDir() + QLatin1Char('/') + id).removeRecursively() && ok;     // no longer in the list
        }
    } else if (!key.isEmpty()) {
        return false;
    } else if (kind == QLatin1String("qml")) {
        for (const QString &d : qmlCaches()) if (QFileInfo(d).isDir() && !QFileInfo(d).isSymLink()) ok = QDir(d).removeRecursively() && ok;
    } else if (kind == QLatin1String("old")) {
        for (const QString &d : oldCaches()) ok = QDir(d).removeRecursively() && ok;
    } else if (kind == QLatin1String("log")) {
        // (the current one is made empty, not removed: another window may be writing it)
        QFile f(logs().first());
        ok = !f.exists() || f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        remove({logs().last()});
    } else if (kind == QLatin1String("programlog")) {
        for (const QString &f : RunLog::files()) if (!RunLog::inUse(f)) remove({f});
    } else if (kind == QLatin1String("reports")) {
        remove(reports());
    } else {
        return false;
    }
    refresh();
    return ok;
}
