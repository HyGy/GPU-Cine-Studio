#ifndef GLWORKLOAD_H
#define GLWORKLOAD_H

#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QList>

#include <atomic>
#include <unistd.h>

// Tells a SLOW pipeline step from a STUCK one, for the engine's watchdogs.
//
// The first use of an effect compiles its shader on GStreamer's GL thread.
// With an empty driver shader cache (new install, new driver) that takes
// seconds, during which no frame, no ASYNC_DONE and no "commited" can come. A
// watchdog that fires then throws the playhead back and starts more work on
// top. A wedged pipeline, in contrast, leaves the GL thread idle.
//
// Measured from outside, by CPU time (/proc/self/task): asking the GL context
// or its elements would take locks the compiling thread holds. Works the same
// for every vendor: "gstglcontext" is GStreamer's thread, "<driver>:sh<n>" are
// Mesa's compiler threads (radeonsi, iris).
class GlWorkload {
public:
    // Call when the watched operation starts.
    void start()
    {
        m_ticks = readTicks();
        m_since.start();
        m_extending.invalidate();
    }

    // Call when the watchdog fires: true = GL work went on since start() / the
    // last call, wait another kStepMs and ask again.
    bool stillWorking()
    {
        if (!m_since.isValid()) return false;
        const qint64 wallMs = qMax<qint64>(1, m_since.elapsed());
        const qint64 now = readTicks();
        const qint64 cpuMs = (now - m_ticks) * 1000 / qMax<long>(1, sysconf(_SC_CLK_TCK));
        m_ticks = now;
        m_since.start();
        if (renderPipelines() > 0) return false;       // cannot tell an export's GL thread from the preview's
        if (cpuMs * 5 < wallMs) return false;          // under 20 % of one core: idle
        if (!m_extending.isValid()) m_extending.start();
        return m_extending.elapsed() < kMaxExtendMs;
    }

    static constexpr int kStepMs = 300;
    static constexpr int kMaxExtendMs = 20000;

    // Number of export pipelines alive (RenderEngine).
    static std::atomic<int> &renderPipelines()
    {
        static std::atomic<int> n{0};
        return n;
    }

private:
    static qint64 readTicks()
    {
        qint64 sum = 0;
        const QString base = QStringLiteral("/proc/self/task");
        const QStringList tids = QDir(base).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &tid : tids) {
            QFile f(base + QLatin1Char('/') + tid + QLatin1String("/stat"));
            if (!f.open(QIODevice::ReadOnly)) continue;    // the thread just ended
            const QByteArray s = f.readAll();
            const int open = s.indexOf('('), close = s.lastIndexOf(')');
            if (open < 0 || close < open) continue;
            const QByteArray name = s.mid(open + 1, close - open - 1);
            if (!name.startsWith("gstglcontext") && !name.contains(":sh")) continue;
            const QList<QByteArray> v = s.mid(close + 2).split(' ');   // v[0] = field 3 (state)
            if (v.size() > 12) sum += v[11].toLongLong() + v[12].toLongLong();   // utime + stime
        }
        return sum;
    }

    qint64 m_ticks = 0;
    QElapsedTimer m_since;
    QElapsedTimer m_extending;
};

#endif // GLWORKLOAD_H
