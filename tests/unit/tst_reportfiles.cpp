#include "core/ReportFiles.h"

#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

class TestReportFiles : public QObject {
    Q_OBJECT
private slots:
    void redacted_data()
    {
        QTest::addColumn<QString>("in");
        QTest::addColumn<QString>("out");
        auto row = [](const char *name, const char *in, const char *out) { QTest::newRow(name) << QString::fromUtf8(in) << QString::fromUtf8(out); };
        row("home", "open /home/jörg/Videos/a.mp4", "open ~/Videos/a.mp4");
        row("home as address", "file:///home/j%C3%B6rg/a%20b.mp4", "file://~/a%20b.mp4");
        row("another home", "/home/jörg2/x", "/home/<user>/x");
        row("disk", "/media/jörg/Disk/x /run/media/anna/y", "/media/<user>/Disk/x /run/media/<user>/y");
        row("names", "jörg on studio-pc: jörg's", "<user> on <host>: <user>'s");
        row("not inside a word", "studio-pcs", "studio-pcs");
        row("setting", "apiKey=abc\nai/token = x y\nvolume=3", "apiKey=<removed>\nai/token = <removed>\nvolume=3");
        row("json", "  \"password\": \"abc\",", "  \"password\": <removed>");
        row("keyframes stay", "keyframesOpen=true\nkeyboard=hu", "keyframesOpen=true\nkeyboard=hu");
        row("empty key", "apiKey=\nvolume=3", "apiKey=\nvolume=3");
        row("known keys", "x sk-abcdefghijklmnop1234 y Bearer abcdefghijk.z", "x <removed> y <removed>");
        row("login", "https://me:pw@host.org/a", "https://<removed>@host.org/a");
        row("mail", "from a.b@mail.example.org!", "from <e-mail>!");
        row("a crash line stays", "/opt/x/gpu-cine-studio(+0x1a2b3c)[0x55d0]", "/opt/x/gpu-cine-studio(+0x1a2b3c)[0x55d0]");
    }
    void redacted()
    {
        QFETCH(QString, in);
        QFETCH(QString, out);
        QCOMPARE(ReportFiles::redacted(in, QStringLiteral("/home/jörg"), QStringLiteral("jörg"), QStringLiteral("studio-pc")), out);
    }
    void commonNamesStay()
    {
        QCOMPARE(ReportFiles::redacted(QStringLiteral("user video"), QStringLiteral("/home/user"), QStringLiteral("user"), QStringLiteral("video")), QStringLiteral("user video"));
    }
    void zip()
    {
        QTemporaryDir dir;
        QByteArray big;
        for (int i = 0; i < 200000; ++i) big += QByteArray::number(i * 7919 % 10007) + '\n';
        QFile f(dir.filePath(QStringLiteral("r.zip")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(ReportFiles::zip({{QStringLiteral("logs/a.txt"), big}, {QStringLiteral("é.txt"), "x"}, {QStringLiteral("empty.txt"), ""}}));
        f.close();
        QProcess p;
        p.start(QStringLiteral("python3"), {QStringLiteral("-c"), QStringLiteral(
            "import sys,zipfile,hashlib\nz=zipfile.ZipFile(sys.argv[1]);assert z.testzip() is None\n"
            "print(z.namelist(),hashlib.md5(z.read('logs/a.txt')).hexdigest(),z.read('\\u00e9.txt'),z.read('empty.txt'))"), f.fileName()});
        QVERIFY(p.waitForFinished());
        QCOMPARE(p.exitCode(), 0);
        QCOMPARE(QString::fromUtf8(p.readAllStandardOutput()).trimmed(),
                 QStringLiteral("['logs/a.txt', 'é.txt', 'empty.txt'] ") + QString::fromLatin1(QCryptographicHash::hash(big, QCryptographicHash::Md5).toHex()) + QStringLiteral(" b'x' b''"));
    }
};
QTEST_GUILESS_MAIN(TestReportFiles)
#include "tst_reportfiles.moc"
