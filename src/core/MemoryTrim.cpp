#include "MemoryTrim.h"

#include <QDebug>
#include <QFile>

#include <malloc.h>
#include <sys/resource.h>
#include <thread>

namespace {
constexpr int kIntervalMs = 5000;
constexpr int kRestingCpuMs = kIntervalMs * 15 / 100;
constexpr qint64 kGrownMb = 200;

qint64 cpuMs()
{
    struct rusage u {};
    ::getrusage(RUSAGE_SELF, &u);
    return qint64(u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1000 + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1000;
}

// Anonymous memory, what is in the swap included.
qint64 usedMb()
{
    QFile f(QStringLiteral("/proc/self/status"));
    if (!f.open(QIODevice::ReadOnly)) return 0;
    qint64 kb = 0;
    for (const QByteArray &line : f.readAll().split('\n'))
        if (line.startsWith("RssAnon:") || line.startsWith("VmSwap:"))
            kb += line.mid(line.indexOf(':') + 1).trimmed().split(' ').first().toLongLong();
    return kb / 1024;
}
}

MemoryTrim::MemoryTrim(QObject *parent) : QObject(parent), m_cpuMs(cpuMs())
{
    m_timer.setInterval(kIntervalMs);
    connect(&m_timer, &QTimer::timeout, this, [this] { look(); });
    m_timer.start();
}

void MemoryTrim::look()
{
    const qint64 cpu = cpuMs(), spent = cpu - m_cpuMs;
    m_cpuMs = cpu;
    const qint64 used = usedMb();
    if (m_measure) {   // the trim started one interval ago
        m_measure = false;
        qInfo("Memory: %lld MB in use after giving freed memory back (%lld MB before)", static_cast<long long>(used), static_cast<long long>(m_baseMb));
        m_baseMb = used;
        return;
    }
    if (used < m_baseMb) m_baseMb = used;
    if (spent > kRestingCpuMs || used < m_baseMb + kGrownMb) return;
    m_baseMb = used;
    m_measure = true;
    std::thread([] { ::malloc_trim(0); }).detach();
}
