#include "RunLog.h"
#include "AppPaths.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef APP_VERSION
#define APP_VERSION "?"
#endif

namespace {

constexpr int KEEP = 10;
constexpr off_t FULL = 5 * 1024 * 1024;   // then it goes to <name>-before.txt and starts again

int g_log = -1, g_terminal = -1, g_marker = -1;
std::atomic<off_t> g_echoed{0};
std::atomic_flag g_echoing = ATOMIC_FLAG_INIT;
std::atomic<bool> g_ended{false};
char g_buildId[64] = {0};
// (never destroyed: the copying thread may still run while the program exits)
QString &logPath() { static auto *s = new QString; return *s; }
QString &markerPath() { static auto *s = new QString; return *s; }
RunLog::Stop &stop() { static auto *s = new RunLog::Stop; return *s; }

// Only system calls: also runs in the crash handler.
void echo()
{
    if (g_log < 0) return;
    for (int i = 0; g_echoing.test_and_set(); ++i) {
        if (i > 200) return;
        usleep(1000);
    }
    char buf[8192];
    off_t at = g_echoed.load();
    ssize_t n;
    while ((n = pread(g_log, buf, sizeof buf, at)) > 0) {
        for (ssize_t done = 0; g_terminal >= 0 && done < n;) {
            const ssize_t w = write(g_terminal, buf + done, size_t(n - done));
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) break;                    // the terminal is gone
            done += w;
        }
        at += n;
    }
    g_echoed = at;
    g_echoing.clear();
}

void writeHeader()
{
    dprintf(g_log, "GPU Cine Studio %s, build %s, %s, pid %d\n", APP_VERSION, g_buildId[0] ? g_buildId : "?",
            QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8().constData(), int(getpid()));
}

void watch(QByteArray path, QString before)
{
    const int in = inotify_init1(IN_CLOEXEC);
    if (in >= 0) inotify_add_watch(in, path.constData(), IN_MODIFY);
    char events[4096];
    while (!g_ended) {
        if (in < 0) usleep(100000);
        else if (read(in, events, sizeof events) < 0 && errno != EINTR) usleep(100000);
        echo();
        if (g_echoed.load() > FULL) {
            QFile::remove(before);
            QFile::copy(logPath(), before);
            if (ftruncate(g_log, 0) == 0) { g_echoed = 0; writeHeader(); }
        }
    }
}

QByteArray bootId()
{
    QFile f(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
}

void readBuildId()
{
    dl_iterate_phdr([](dl_phdr_info *info, size_t, void *) -> int {
        for (int i = 0; i < info->dlpi_phnum; ++i) {
            const auto &ph = info->dlpi_phdr[i];
            if (ph.p_type != PT_NOTE) continue;
            const char *p = reinterpret_cast<const char *>(info->dlpi_addr + ph.p_vaddr), *e = p + ph.p_memsz;
            while (p + sizeof(ElfW(Nhdr)) <= e) {
                const auto *n = reinterpret_cast<const ElfW(Nhdr) *>(p);
                const char *name = p + sizeof *n, *desc = name + ((n->n_namesz + 3) & ~3u);
                if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 && !memcmp(name, "GNU", 4)) {
                    for (unsigned k = 0; k < n->n_descsz && 2 * k + 2 < sizeof g_buildId; ++k)
                        snprintf(g_buildId + 2 * k, 3, "%02x", static_cast<unsigned char>(desc[k]));
                    return 1;
                }
                p = desc + ((n->n_descsz + 3) & ~3u);
            }
        }
        return 1;                                 // only the first one: the program itself
    }, nullptr);
}

// Nobody holds the lock on it: its program is gone.
bool abandoned(const QString &marker)
{
    const int fd = open(QFile::encodeName(marker).constData(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    const bool free = flock(fd, LOCK_EX | LOCK_NB) == 0;
    close(fd);
    return free;
}

QByteArray tail(const QString &path, qint64 bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    if (f.size() > bytes) f.seek(f.size() - bytes);
    return f.read(bytes);
}

void lookForLastStop(const QDir &dir)
{
    // (oldest first: the newest one stays in stop())
    for (const QString &n : dir.entryList({QStringLiteral("*.running")}, QDir::Files, QDir::Name)) {
        const QString marker = dir.filePath(n);
        if (!abandoned(marker)) continue;
        QFile f(marker);
        const QByteArray boot = f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
        f.close();
        QFile::remove(marker);
        RunLog::Stop s;
        s.log = dir.filePath(n.chopped(8) + QStringLiteral(".txt"));
        s.kind = RunLog::kindFromText(tail(s.log, 256 * 1024));
        // Without a trace in the log and before the machine was started: a power cut or a shutdown.
        if (s.kind == RunLog::Stop::None && boot == bootId()) s.kind = RunLog::Stop::Killed;
        if (s.kind != RunLog::Stop::None) stop() = s;
    }
}

} // namespace

namespace RunLog {

QString folder() { return AppPaths::configDir() + QStringLiteral("/logs"); }
QString currentFile() { return logPath(); }
const Stop &lastStop() { return stop(); }
const char *buildId() { return g_buildId; }
void echoFromSignal() { echo(); }

QStringList files()
{
    const QDir d(folder());
    QStringList l;
    for (const QString &n : d.entryList({QStringLiteral("*.txt")}, QDir::Files | QDir::NoSymLinks, QDir::Name | QDir::Reversed)) l << d.filePath(n);
    return l;
}

bool inUse(const QString &file)
{
    QString stem = file.chopped(4);
    if (stem.endsWith(QLatin1String("-before"))) stem.chop(7);
    const QString marker = stem + QStringLiteral(".running");
    return QFile::exists(marker) && !abandoned(marker);
}

Stop::Kind kindFromText(const QByteArray &text)
{
    if (text.contains("=== GPU Cine Studio crashed:")) return Stop::Crash;
    const int hang = text.lastIndexOf("HANG: UI thread not responding");
    return hang >= 0 && text.indexOf("UI thread recovered", hang) < 0 ? Stop::Freeze : Stop::None;
}

void start()
{
    readBuildId();
    // Without a terminal Qt may write its messages to the system journal instead.
    qputenv("QT_FORCE_STDERR_LOGGING", "1");
    // The time in front of every message, on the terminal and in the file (QT_MESSAGE_PATTERN wins).
    qSetMessagePattern(QStringLiteral("%{time HH:mm:ss.zzz} %{if-category}%{category}: %{endif}%{message}"));
    if (qgetenv("GCS_RUN_LOG") == "0") return;

    const QDir dir(folder());
    if (!QDir().mkpath(dir.path())) return;
    chmod(QFile::encodeName(dir.path()).constData(), 0700);
    lookForLastStop(dir);
    int kept = 0;
    for (const QString &f : files())
        if (f != stop().log && !inUse(f) && !f.endsWith(QLatin1String("-before.txt")) && ++kept >= KEEP) {
            QFile::remove(f);
            QFile::remove(f.chopped(4) + QStringLiteral("-before.txt"));
        }

    const QString stem = dir.filePath(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")) + QLatin1Char('-') + QString::number(getpid()));
    const QByteArray path = QFile::encodeName(stem + QStringLiteral(".txt"));
    g_log = open(path.constData(), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (g_log < 0) return;
    logPath() = stem + QStringLiteral(".txt");
    markerPath() = stem + QStringLiteral(".running");
    g_marker = open(QFile::encodeName(markerPath()).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (g_marker >= 0) {
        flock(g_marker, LOCK_EX | LOCK_NB);
        dprintf(g_marker, "%s\n", bootId().constData());
    }
    writeHeader();
    g_echoed = lseek(g_log, 0, SEEK_END);         // (the terminal does not need the first line)

    fflush(stderr);
    g_terminal = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
    dup2(g_log, STDERR_FILENO);
    std::thread(watch, path, stem + QStringLiteral("-before.txt")).detach();
    atexit(end);
}

void end()
{
    if (g_log < 0 || g_ended.exchange(true)) return;
    fflush(stderr);
    echo();
    // What the last destructors still say goes to the terminal directly.
    if (g_terminal >= 0) dup2(g_terminal, STDERR_FILENO);
    if (g_marker >= 0) unlink(QFile::encodeName(markerPath()).constData());
}

} // namespace RunLog
