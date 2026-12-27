#include "ProblemReport.h"
#include "AppPaths.h"
#include "BackendManager.h"
#include "ReportFiles.h"
#include "RunLog.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSaveFile>
#include <QScreen>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUrl>
#include <QUrlQuery>

namespace {

constexpr qint64 MOST = 2 * 1024 * 1024;   // of one file: its beginning and its end

QByteArray readPart(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    if (f.size() <= MOST) return f.readAll();
    const QByteArray head = f.read(64 * 1024);
    f.seek(f.size() - MOST);
    return head + "\n[... left out: the file is " + QByteArray::number(f.size()) + " bytes ...]\n" + f.read(MOST);
}

QString firstLine(const QString &path, const QByteArray &startingWith = {})
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    for (const QByteArray &l : f.readAll().split('\n'))
        if (l.startsWith(startingWith)) return QString::fromUtf8(l).trimmed();
    return {};
}

QString clean(const QString &t)
{
    return ReportFiles::redacted(t, QDir::homePath(), qEnvironmentVariable("USER", QDir::home().dirName()), QSysInfo::machineHostName());
}

} // namespace

ProblemReport::ProblemReport(BackendManager *backend, QObject *parent) : QObject(parent), m_backend(backend) {}

QString ProblemReport::lastStop() const
{
    // (automated tests kill the program all the time)
    if (qEnvironmentVariableIsSet("GCS_TEST_API") && qgetenv("GCS_TEST_LAST_STOP") != "1") return {};
    switch (RunLog::lastStop().kind) {
        case RunLog::Stop::Crash: return QStringLiteral("crash");
        case RunLog::Stop::Freeze: return QStringLiteral("freeze");
        case RunLog::Stop::Killed: return QStringLiteral("killed");
        case RunLog::Stop::None: break;
    }
    return {};
}

QString ProblemReport::logFolder() const { return RunLog::folder(); }

QString ProblemReport::issuePage() const
{
    // Only headings and the version: the page is public.
    QUrl u(QStringLiteral("https://github.com/HyGy/GPU-Cine-Studio/issues/new"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("body"), QStringLiteral("**What happened?**\n\n\n**What did you do before it?**\n\n\n**Report file**\n"
                                                          "(drag the saved .zip file here)\n\n\nVersion: %1\n").arg(m_backend->appVersion()));
    u.setQuery(q);
    return u.toString(QUrl::FullyEncoded);
}

QString ProblemReport::defaultPath() const
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (dir.isEmpty() || !QFileInfo(dir).isDir()) dir = QDir::homePath();
    return dir + QStringLiteral("/gpu-cine-studio-report-") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")) + QStringLiteral(".zip");
}

QString ProblemReport::systemText() const
{
    QStringList l;
    auto add = [&l](const QString &name, const QString &value) { if (!value.isEmpty()) l << name + QStringLiteral(": ") + value; };
    add(QStringLiteral("GPU Cine Studio"), m_backend->appVersion());
    add(QStringLiteral("Build"), QString::fromLatin1(RunLog::buildId()));
    add(QStringLiteral("Package"), qEnvironmentVariableIsSet("APPIMAGE") ? QStringLiteral("AppImage")
                                    : qEnvironmentVariableIsSet("GCS_APPIMAGE") ? QStringLiteral(".deb or unpacked AppImage") : QStringLiteral("own build"));
    add(QStringLiteral("System"), QSysInfo::prettyProductName() + QStringLiteral(", kernel ") + QSysInfo::kernelVersion());
    add(QStringLiteral("Desktop"), qEnvironmentVariable("XDG_CURRENT_DESKTOP") + QStringLiteral(", ") + qEnvironmentVariable("XDG_SESSION_TYPE")
                                       + QStringLiteral(", Qt platform ") + QGuiApplication::platformName());
    add(QStringLiteral("Qt"), QString::fromLatin1(qVersion()));
    add(QStringLiteral("GStreamer"), m_backend->gstreamerVersion());
    add(QStringLiteral("Video output"), m_backend->videoOutputMethod() + (m_backend->videoOutputFallback() ? QStringLiteral(" (fallback)") : QString()));
    add(QStringLiteral("Mode"), (m_backend->cpuMode() ? QStringLiteral("CPU") : QStringLiteral("GPU")) + QStringLiteral(", decoder ") + m_backend->preferredDecoder());
    add(QStringLiteral("Processor"), firstLine(QStringLiteral("/proc/cpuinfo"), "model name").section(QLatin1Char(':'), 1).trimmed());
    for (const char *k : {"MemTotal", "MemAvailable", "SwapFree"})
        add(QString::fromLatin1(k), firstLine(QStringLiteral("/proc/meminfo"), k).section(QLatin1Char(':'), 1).trimmed());
    add(QStringLiteral("NVIDIA driver"), firstLine(QStringLiteral("/proc/driver/nvidia/version")));
    for (const QScreen *s : QGuiApplication::screens())
        add(QStringLiteral("Screen"), QStringLiteral("%1 x %2, scale %3").arg(s->size().width()).arg(s->size().height()).arg(s->devicePixelRatio()));
    for (const QVariant &v : m_backend->gpuDevices()) {
        l << QString() << QStringLiteral("Device");
        const QVariantMap m = v.toMap();
        for (auto it = m.begin(); it != m.end(); ++it) {
            if (it.key().contains(QLatin1String("uuid"), Qt::CaseInsensitive) || it.key().contains(QLatin1String("serial"), Qt::CaseInsensitive)) continue;
            const QString value = it.value().canConvert<QStringList>() ? it.value().toStringList().join(QStringLiteral(", ")) : it.value().toString();
            add(QStringLiteral("  ") + it.key(), value);
        }
    }
    return l.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QVariantList ProblemReport::contents(const QString &projectFile) const
{
    QVariantList l;
    auto add = [&l](const QString &name, const QString &about, const QString &text) {
        if (text.isEmpty()) return;
        const QString t = clean(text);
        l << QVariantMap{{QStringLiteral("name"), name}, {QStringLiteral("about"), about}, {QStringLiteral("text"), t}, {QStringLiteral("bytes"), double(t.toUtf8().size())}};
    };
    auto addFile = [&add](const QString &name, const QString &about, const QString &path) { add(name, about, QString::fromUtf8(readPart(path))); };

    add(QStringLiteral("system.txt"), QStringLiteral("Version, system, graphics card"), systemText());

    const QString stopped = RunLog::lastStop().log;
    int n = 0;
    auto addLog = [&](const QString &f) {
        const QString about = f == stopped ? QStringLiteral("Messages of the program: the run that ended unexpectedly")
                            : f == RunLog::currentFile() ? QStringLiteral("Messages of the program: now") : QStringLiteral("Messages of the program: an earlier run");
        addFile(QStringLiteral("logs/") + QFileInfo(f).fileName(), about, f);
        ++n;
    };
    if (!stopped.isEmpty()) addLog(stopped);
    for (const QString &f : RunLog::files())
        if (n < 4 && f != stopped) addLog(f);

    const QDir config(AppPaths::configDir());
    addFile(QStringLiteral("crash.log"), QStringLiteral("Where earlier crashes happened"), config.filePath(QStringLiteral("crash.log")));
    const QStringList hangs = config.entryList({QStringLiteral("hang-*.txt")}, QDir::Files | QDir::NoSymLinks, QDir::Name | QDir::Reversed);
    for (const QString &h : hangs.mid(0, 3))
        if (QFileInfo(config.filePath(h)).lastModified().daysTo(QDateTime::currentDateTime()) <= 30)
            addFile(h, QStringLiteral("What the program did when it stopped responding"), config.filePath(h));
    addFile(QStringLiteral("operation_log.txt"), QStringLiteral("Editing operations (Settings > Debug)"), config.filePath(QStringLiteral("operation_log.txt")));
    addFile(QStringLiteral("settings.txt"), QStringLiteral("Settings of the program"), config.filePath(QStringLiteral("gpu-cine-studio.conf")));
    if (!projectFile.isEmpty()) {
        QFile f(projectFile);
        if (f.open(QIODevice::ReadOnly)) add(QStringLiteral("project.gpucs"), QStringLiteral("The project, as last saved (no media)"), QString::fromUtf8(f.readAll()));
    }
    return l;
}

QString ProblemReport::save(const QString &path, const QVariantList &files, const QString &description) const
{
    QList<QPair<QString, QByteArray>> l;
    if (!description.trimmed().isEmpty()) l << qMakePair(QStringLiteral("description.txt"), description.toUtf8());
    for (const QVariant &v : files) {
        const QVariantMap m = v.toMap();
        l << qMakePair(m.value(QStringLiteral("name")).toString(), m.value(QStringLiteral("text")).toString().toUtf8());
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(ReportFiles::zip(l)) < 0 || !f.commit()) return f.errorString();
    return {};
}
