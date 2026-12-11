// Unit tests for src/core/ai/McpCommon (MCP phase 2, slice 1): runtime dir
// checks, atomic discovery files, stale-instance detection, framing.
#include <QtTest>

#include <QJsonDocument>
#include <QTemporaryDir>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "core/ai/McpCommon.h"

class TstMcpCommon : public QObject {
    Q_OBJECT

    QString exeName() const { return Mcp::procExeName(QCoreApplication::applicationPid()); }

    // A pid that existed a moment ago and is gone now.
    qint64 deadPid()
    {
        const pid_t pid = ::fork();
        if (pid == 0) ::_exit(0);
        if (pid < 0) return 0;
        ::waitpid(pid, nullptr, 0);
        return pid;
    }

private slots:
    void runtimeDirOverride()
    {
        qputenv("GCS_MCP_RUNTIME_DIR", "/tmp/x//y/");
        QCOMPARE(Mcp::runtimeDir(), QStringLiteral("/tmp/x/y"));
        qunsetenv("GCS_MCP_RUNTIME_DIR");
        qputenv("XDG_RUNTIME_DIR", "/run/user/4242");
        QCOMPARE(Mcp::runtimeDir(), QStringLiteral("/run/user/4242/gpu-cine-studio"));
    }

    void ensureDirCreates0700()
    {
        QTemporaryDir t;
        const QString d = t.path() + "/rt";
        QString err;
        QVERIFY2(Mcp::ensureRuntimeDir(d, &err), qPrintable(err));
        QCOMPARE(Mcp::fileMode(d), 0700);
        QVERIFY(Mcp::checkRuntimeDir(d, &err));
    }

    void ensureDirRefusesWrongMode()
    {
        QTemporaryDir t;
        const QString d = t.path() + "/rt";
        QVERIFY(::mkdir(QFile::encodeName(d).constData(), 0755) == 0);
        ::chmod(QFile::encodeName(d).constData(), 0755);
        QString err;
        QVERIFY(!Mcp::ensureRuntimeDir(d, &err));
        QVERIFY(err.contains("0700"));
        QVERIFY(!Mcp::checkRuntimeDir(d, &err));
    }

    void ensureDirRefusesSymlink()
    {
        QTemporaryDir t;
        const QString real = t.path() + "/real";
        const QString link = t.path() + "/rt";
        QVERIFY(::mkdir(QFile::encodeName(real).constData(), 0700) == 0);
        QVERIFY(::symlink(QFile::encodeName(real).constData(), QFile::encodeName(link).constData()) == 0);
        QString err;
        QVERIFY(!Mcp::ensureRuntimeDir(link, &err));
        QVERIFY(err.contains("symlink"));
    }

    void ensureDirRefusesFile()
    {
        QTemporaryDir t;
        const QString f = t.path() + "/rt";
        QFile file(f);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        QString err;
        QVERIFY(!Mcp::ensureRuntimeDir(f, &err));
    }

    void atomicWrite0600()
    {
        QTemporaryDir t;
        const QString p = t.path() + "/123.json";
        QString err;
        QVERIFY2(Mcp::writeFileAtomic(p, "{\"a\":1}", &err), qPrintable(err));
        QCOMPARE(Mcp::fileMode(p), 0600);
        QFile f(p);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("{\"a\":1}"));
        QVERIFY(!QFileInfo::exists(p + ".tmp"));
        // Overwrite keeps 0600 and replaces the content.
        QVERIFY(Mcp::writeFileAtomic(p, "{}", &err));
        QCOMPARE(Mcp::fileMode(p), 0600);
    }

    void socketPathLimit()
    {
        QVERIFY(Mcp::socketPathFits(QString(107, 'a')));
        QVERIFY(!Mcp::socketPathFits(QString(108, 'a')));
    }

    void procInfo()
    {
        const qint64 me = QCoreApplication::applicationPid();
        QVERIFY(Mcp::procStartTime(me) > 0);
        QCOMPARE(exeName(), QStringLiteral("tst_mcpcommon"));
        QVERIFY(Mcp::pidAlive(me));
        QVERIFY(Mcp::isLiveInstance(me, Mcp::procStartTime(me), exeName()));
        QVERIFY(!Mcp::isLiveInstance(me, Mcp::procStartTime(me) + 1, exeName()));   // pid reused
        QVERIFY(!Mcp::isLiveInstance(me, -1));                                        // foreign exe
        const qint64 dead = deadPid();
        QVERIFY(dead > 0);
        QVERIFY(!Mcp::pidAlive(dead));
    }

    void discoveryRoundTrip()
    {
        QTemporaryDir t;
        Mcp::InstanceInfo i;
        i.pid = 77;
        i.startTime = 1234;
        i.instanceId = "abc";
        i.socket = t.path() + "/77.sock";
        i.lastActiveMs = 99;
        i.projectName = "P";
        i.readOnly = true;
        const QString p = Mcp::discoveryPathFor(t.path(), 77);
        QVERIFY(Mcp::writeFileAtomic(p, QJsonDocument(Mcp::discoveryJson(i)).toJson(), nullptr));
        auto r = Mcp::readDiscovery(p);
        QVERIFY(r.has_value());
        QCOMPARE(r->pid, 77);
        QCOMPARE(r->startTime, 1234);
        QCOMPARE(r->projectName, QStringLiteral("P"));
        QVERIFY(r->readOnly);
        QFile bad(t.path() + "/bad.json");
        QVERIFY(bad.open(QIODevice::WriteOnly));
        bad.write("{nope");
        bad.close();
        QVERIFY(!Mcp::readDiscovery(t.path() + "/bad.json").has_value());
    }

    void staleCleanup()
    {
        QTemporaryDir t;
        const QString d = t.path();
        const qint64 me = QCoreApplication::applicationPid();
        const qint64 dead = deadPid();
        auto writeJson = [&](qint64 pid, qint64 startTime, qint64 lastActive = 0) {
            Mcp::InstanceInfo i;
            i.pid = pid;
            i.startTime = startTime;
            i.lastActiveMs = lastActive;
            QVERIFY(Mcp::writeFileAtomic(Mcp::discoveryPathFor(d, pid),
                                         QJsonDocument(Mcp::discoveryJson(i)).toJson(), nullptr));
        };
        auto touch = [&](const QString &name) {
            QFile f(d + "/" + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
        };

        // Dead pid: both files go.
        writeJson(dead, 1);
        touch(QString::number(dead) + ".sock");
        // Live "instance" (this test process, right startTime): untouched.
        writeJson(me, Mcp::procStartTime(me), 5);
        touch(QString::number(me) + ".sock");
        // Other files are never touched.
        touch("notes.txt");

        QStringList removed = Mcp::cleanupStale(d, /*ownPid*/ 1, exeName());
        removed.sort();
        QStringList expected{QString::number(dead) + ".json", QString::number(dead) + ".sock"};
        expected.sort();
        QCOMPARE(removed, expected);
        QVERIFY(QFileInfo::exists(Mcp::discoveryPathFor(d, me)));
        QVERIFY(QFileInfo::exists(d + "/notes.txt"));

        // liveInstances sees the live one.
        const auto live = Mcp::liveInstances(d, 0, exeName());
        QCOMPARE(live.size(), 1);
        QCOMPARE(live.first().pid, me);
        QVERIFY(Mcp::liveInstances(d, me, exeName()).isEmpty());   // excludePid

        // Pid reuse: same live pid, wrong startTime -> stale.
        writeJson(me, Mcp::procStartTime(me) + 7);
        removed = Mcp::cleanupStale(d, 1, exeName());
        QVERIFY(removed.contains(QString::number(me) + ".json"));
        QVERIFY(removed.contains(QString::number(me) + ".sock"));

        // Foreign exe (live pid, right startTime, not gpu-cine-studio) -> stale.
        writeJson(me, Mcp::procStartTime(me));
        removed = Mcp::cleanupStale(d, 1);
        QCOMPARE(removed, QStringList{QString::number(me) + ".json"});

        // Own pid is never touched.
        writeJson(me, 1);
        QVERIFY(Mcp::cleanupStale(d, me).isEmpty());
    }

    void versions()
    {
        QCOMPARE(Mcp::negotiateVersion("2025-11-25"), QStringLiteral("2025-11-25"));
        QCOMPARE(Mcp::negotiateVersion("2025-03-26"), QStringLiteral("2025-03-26"));
        QCOMPARE(Mcp::negotiateVersion("2024-11-05"), QStringLiteral("2025-06-18"));
        QCOMPARE(Mcp::negotiateVersion(""), QStringLiteral("2025-06-18"));
        QVERIFY(Mcp::hasStructuredContent("2025-06-18"));
        QVERIFY(!Mcp::hasStructuredContent("2025-03-26"));
    }

    void toolResultShape()
    {
        const QJsonObject s{{"a", 1}};
        QJsonObject r = Mcp::toolResult(s, false, "2025-06-18");
        QCOMPARE(r.value("structuredContent").toObject(), s);
        QCOMPARE(r.value("isError").toBool(), false);
        QCOMPARE(QJsonDocument::fromJson(r.value("content").toArray().at(0).toObject().value("text").toString().toUtf8()).object(), s);
        r = Mcp::toolResult(s, false, "2025-03-26");
        QVERIFY(!r.contains("structuredContent"));
        r = Mcp::toolResult(s, true, "2025-11-25");
        QVERIFY(!r.contains("structuredContent"));
        QVERIFY(r.value("isError").toBool());
    }

    void lineReader()
    {
        Mcp::LineReader r(10);
        r.append("abc\n\n  de");
        QByteArray l;
        QVERIFY(r.next(&l));
        QCOMPARE(l, QByteArray("abc"));
        QVERIFY(!r.next(&l));
        r.append("f\n");
        QVERIFY(r.next(&l));
        QCOMPARE(l, QByteArray("def"));
        QVERIFY(!r.overflow());
        r.append("0123456789012");
        QVERIFY(r.overflow());
        Mcp::LineReader r2(4);
        r2.append("0123456789\nab\n");
        QVERIFY(!r2.next(&l));
        QVERIFY(r2.overflow());
    }

    void clientName()
    {
        QCOMPARE(Mcp::sanitizeClientName(""), QStringLiteral("MCP client"));
        QCOMPARE(Mcp::sanitizeClientName("  claude\n code\t"), QStringLiteral("claude code"));
        QCOMPARE(Mcp::sanitizeClientName(QString(100, 'x')).size(), 40);
    }

    void idKeys()
    {
        QVERIFY(Mcp::idKey(QJsonValue(1)) != Mcp::idKey(QJsonValue("1")));
        QCOMPARE(Mcp::idKey(QJsonValue(2)), Mcp::idKey(QJsonValue(2.0)));
    }
};

QTEST_GUILESS_MAIN(TstMcpCommon)
#include "tst_mcpcommon.moc"
