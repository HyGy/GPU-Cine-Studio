// GpuLoadMonitor::vaFreeMemoryText() on made-up /sys/class/drm trees.
#include <QtTest>
#include <QTemporaryDir>
#include "core/GpuLoadMonitor.h"

class TstGpuFreeMemory : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    int m_n = 0;

    static void put(const QString &file, const QByteArray &text)
    {
        QDir().mkpath(QFileInfo(file).path());
        QFile f(file);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(text + "\n");
    }
    QString tree() { return m_dir.filePath(QString::number(++m_n)); }
    QString meminfo()
    {
        const QString f = m_dir.filePath("meminfo");
        put(f, "MemTotal:       32000000 kB\nMemFree:         1000000 kB\nMemAvailable:   22334668 kB");
        return f;
    }

private slots:
    void amdBehindNvidia()
    {
        const QString d = tree();
        put(d + "/renderD128/device/vendor", "0x10de");
        put(d + "/renderD129/device/vendor", "0x1002");
        put(d + "/renderD129/device/mem_info_vram_total", "17163091968");
        put(d + "/renderD129/device/mem_info_vram_used", "3204448256");
        QCOMPARE(GpuLoadMonitor::vaFreeMemoryText(d, meminfo()), QString(" | VRAM 13.0 GiB free"));
    }
    void intelIntegrated()
    {
        const QString d = tree();
        put(d + "/renderD128/device/vendor", "0x8086");
        put(d + "/renderD128/device/uevent", "DRIVER=i915\nPCI_SLOT_NAME=0000:00:02.0");
        QCOMPARE(GpuLoadMonitor::vaFreeMemoryText(d, meminfo()), QString(" | RAM 21.3 GiB free"));
    }
    void notKnown()
    {
        const QString d = tree();
        QCOMPARE(GpuLoadMonitor::vaFreeMemoryText(d, meminfo()), QString());
        put(d + "/renderD128/device/vendor", "0x8086");       // discrete Intel
        put(d + "/renderD128/device/uevent", "PCI_SLOT_NAME=0000:03:00.0");
        QCOMPARE(GpuLoadMonitor::vaFreeMemoryText(d, meminfo()), QString());
        const QString a = tree();
        put(a + "/renderD128/device/vendor", "0x1002");       // no memory files
        QCOMPARE(GpuLoadMonitor::vaFreeMemoryText(a, meminfo()), QString());
    }
};

QTEST_GUILESS_MAIN(TstGpuFreeMemory)
#include "tst_gpufreememory.moc"
