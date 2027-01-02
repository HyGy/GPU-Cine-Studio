// AI models: the built-in list, the messages to the worker process, the
// check of downloaded archives (src/core/ml).
#include <QSet>
#include <QtTest>

#include "core/ml/AiArchive.h"
#include "core/ml/AiCatalogue.h"
#include "core/ml/AiMessage.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtEndian>

class TstAiModels : public QObject {
    Q_OBJECT

    static QByteArray builtIn()
    {
        QFile f(QStringLiteral(GCS_SOURCE_DIR "/src/core/ml/models.json"));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    static QByteArray raw(const QByteArray &json, const QByteArray &payload = {})
    {
        const quint32 n = qToLittleEndian(quint32(json.size()));
        return QByteArray(reinterpret_cast<const char *>(&n), 4) + json + payload;
    }
    // python writes the archives: names `tar` and `zip` would refuse to make
    static bool python(const QString &code, const QStringList &args)
    {
        QProcess p;
        p.setProcessChannelMode(QProcess::ForwardedChannels);
        p.start(QStringLiteral("python3"), QStringList{QStringLiteral("-I"), QStringLiteral("-c"), code} + args);
        return p.waitForFinished(30000) && p.exitCode() == 0;
    }

private slots:
    // The languages of BuzzASR, as scripts/make-buzzasr-list.py wrote them.
    void languages()
    {
        QFile f(QStringLiteral(GCS_SOURCE_DIR "/src/core/ml/buzzasr.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QString error;
        const AiCatalogue c = AiCatalogue::parse(f.readAll(), false, &error);
        QCOMPARE(error, QString());
        QCOMPARE(c.models.size(), 102);
        QSet<QString> seen;
        for (const AiEntry &e : c.models) {
            QVERIFY2(e.family == QLatin1String("buzzasr") && e.engine == QLatin1String("whisper") && !e.wordTimes.isEmpty(), qPrintable(e.id));
            QVERIFY2(!e.languageName.isEmpty() && !e.prompt.isEmpty() && e.errors > 0 && e.errorsPlain > 0, qPrintable(e.id));
            QCOMPARE(e.id, QStringLiteral("buzzasr-") + e.language);
            QCOMPARE(e.files.size(), 3);
            seen << e.language;
        }
        QCOMPARE(seen.size(), 102);
        QCOMPARE(c.model(QStringLiteral("buzzasr-ig"))->prompt, QStringLiteral("yo"));
    }

    // The packs of TinyASR, as scripts/make-tinyasr-list.py wrote them.
    void tinyPacks()
    {
        QFile f(QStringLiteral(GCS_SOURCE_DIR "/src/core/ml/tinyasr.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QString error;
        const AiCatalogue c = AiCatalogue::parse(f.readAll(), false, &error);
        QCOMPARE(error, QString());
        QCOMPARE(c.models.size(), 38);
        QSet<QString> seen;
        for (const AiEntry &e : c.models) {
            QVERIFY2(e.family == QLatin1String("tinyasr") && e.engine == QLatin1String("tinyasr") && e.devices == QStringList{QStringLiteral("cpu")}, qPrintable(e.id));
            QVERIFY2(e.files.size() == 2 && e.files.at(1).name == QLatin1String("silero_vad.onnx.gz"), qPrintable(e.id));
            const QStringList codes = e.language.split(QLatin1Char(','));
            QCOMPARE(e.languageName.split(QStringLiteral(", ")).size(), codes.size());
            for (const QString &l : codes) seen << l;
        }
        QCOMPARE(seen.size(), 94);       // (bn, en and fa are in several)
    }

    void gunzip()
    {
        QTemporaryDir dir;
        const QString plain = dir.filePath(QStringLiteral("a")), gz = plain + QStringLiteral(".gz");
        const QByteArray text = QByteArray("speech ").repeated(300000);
        { QFile f(plain); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(text); }
        QCOMPARE(QProcess::execute(QStringLiteral("gzip"), {QStringLiteral("-k"), plain}), 0);
        QString error;
        QCOMPARE(AiArchive::gunzip(gz, 1 << 24, &error), text);
        QCOMPARE(error, QString());
        QVERIFY(AiArchive::gunzip(gz, 1 << 20, &error).isEmpty() && !error.isEmpty());      // bigger than allowed
        QVERIFY(AiArchive::gunzip(plain, 1 << 24, &error).isEmpty());                        // not one
        QFile half(gz);
        QVERIFY(half.resize(half.size() / 2));
        QVERIFY(AiArchive::gunzip(gz, 1 << 24, &error).isEmpty());
    }

    void catalogue()
    {
        QString error;
        const AiCatalogue c = AiCatalogue::parse(builtIn(), false, &error);
        QCOMPARE(error, QString());
        QCOMPARE(c.models.size(), 17);
        QCOMPARE(c.runtimes.size(), 2);
        const AiEntry *small = c.model(QStringLiteral("autolut-v4-small"));
        QVERIFY(small);
        QCOMPARE(small->downloadSize(), 53604574);
        QCOMPARE(small->attribution, QStringLiteral("AI Color Correction by Mario Bock"));
        for (const AiEntry &m : c.models) {
            if (!m.graph.isEmpty()) {       // ours, and it names the file of the author
                QFile f(QStringLiteral(GCS_SOURCE_DIR "/src/core/ml/") + m.graph);
                QVERIFY(f.open(QIODevice::ReadOnly));
                QVERIFY(f.readAll().contains(m.files.first().name.toUtf8()));
            }
            if (m.engine == QLatin1String("whisper")) {     // comes with the program
                QVERIFY(m.runtimes.isEmpty() && !m.wordTimes.isEmpty());
                QCOMPARE(m.files.last().name, QStringLiteral("ggml-silero-v6.2.0.bin"));
                continue;
            }
            if (m.engine == QLatin1String("voice")) {       // a program: needs nothing, runs on the CPU
                QVERIFY(m.runtimes.isEmpty() && m.devices == QStringList{QStringLiteral("cpu")});
                continue;
            }
            // exactly one runtime for the CPU, one part for the GPU
            int cpu = 0, gpu = 0;
            for (const QString &r : m.runtimes) {
                cpu += c.runtime(r)->devices.contains(QLatin1String("cpu"));
                gpu += c.runtime(r)->devices.contains(QLatin1String("gpu"));
            }
            QCOMPARE(cpu, 1);
            QCOMPARE(gpu, 1);
        }
    }

    void catalogueRefused_data()
    {
        QTest::addColumn<QString>("from");
        QTest::addColumn<QString>("to");
        QTest::newRow("http") << "https://github.com/bockmar06/autolut/releases" << "http://github.com/bockmar06/autolut/releases";
        QTest::newRow("local server") << "https://github.com/bockmar06/autolut/releases" << "http://127.0.0.1/autolut/releases";
        QTest::newRow("password in address") << "https://github.com/bockmar06/autolut/releases" << "https://a:b@github.com/x";
        QTest::newRow("size") << "53604574" << "0";
        QTest::newRow("hash") << "ed1916dd" << "ED1916DD";
        QTest::newRow("short hash") << "ed1916dd" << "ed1916";
        QTest::newRow("same id") << "\"autolut-v4-base\"" << "\"autolut-v4-small\"";
        QTest::newRow("id is a path") << "\"autolut-v4-base\"" << "\"../x\"";
        QTest::newRow("version is a path") << "\"4.0.0\"" << "\"..\"";
        QTest::newRow("file is a path") << "\"autolut_v4_base_fp16.onnx\"" << "\"a/b.onnx\"";
        QTest::newRow("runtime") << "\"onnxruntime-webgpu\"\n" << "\"other\"\n";
        QTest::newRow("device") << "\"gpu\"" << "\"npu\"";
        QTest::newRow("schema") << "\"schema\": 1" << "\"schema\": 2";
        QTest::newRow("not JSON") << "{" << "[";
    }
    void catalogueRefused()
    {
        QFETCH(QString, from);
        QFETCH(QString, to);
        QString text = QString::fromUtf8(builtIn()), error;
        QVERIFY(text.contains(from));
        const AiCatalogue c = AiCatalogue::parse(text.replace(from, to).toUtf8(), false, &error);
        QVERIFY(!error.isEmpty());
        QVERIFY(c.models.isEmpty() && c.runtimes.isEmpty());
    }

    void messages()
    {
        AiMessage m;
        m.header = QJsonObject{{"id", 7}, {"cmd", "run"}};
        m.tensors = {{"x", "f32", {1, 2, 3}, QByteArray(24, 'a')}, {"free", "i64", {}, QByteArray(8, 'b')},
                     {"none", "f16", {0, 5}, {}}};
        QString error;
        const QByteArray one = m.encode(&error);
        QCOMPARE(error, QString());
        // two messages, byte by byte
        AiMessageReader r;
        int got = 0;
        for (const char c : one + one) {
            r.feed(QByteArray(1, c));
            AiMessage out;
            while (r.next(&out)) {
                ++got;
                QCOMPARE(out.header.value("cmd").toString(), QStringLiteral("run"));
                QCOMPARE(out.tensors.size(), 3);
                QCOMPARE(out.tensors[0].data, m.tensors[0].data);
                QCOMPARE(out.tensors[0].shape, m.tensors[0].shape);
                QCOMPARE(out.tensors[1].data, m.tensors[1].data);
                QCOMPARE(out.tensors[2].data.size(), 0);
            }
        }
        QCOMPARE(r.error(), QString());
        QCOMPARE(got, 2);
    }

    void brokenMessages_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("no header") << QByteArray(4, '\0');
        QTest::newRow("huge header") << QByteArray(4, '\xff');
        QTest::newRow("not JSON") << raw("hello");
        QTest::newRow("huge payload") << raw("{\"payload\":99999999999}");
        QTest::newRow("negative payload") << raw("{\"payload\":-1}");
        QTest::newRow("payload is text") << raw("{\"payload\":\"4\"}");
        QTest::newRow("payload without a tensor") << raw("{\"payload\":4}", "abcd");
        QTest::newRow("tensor longer than the payload")
            << raw("{\"payload\":4,\"tensors\":[{\"name\":\"x\",\"type\":\"f32\",\"shape\":[2],\"bytes\":8}]}", "abcd");
        QTest::newRow("shape and bytes differ")
            << raw("{\"payload\":4,\"tensors\":[{\"name\":\"x\",\"type\":\"f32\",\"shape\":[2],\"bytes\":4}]}", "abcd");
        QTest::newRow("shape overflows")
            << raw("{\"payload\":0,\"tensors\":[{\"name\":\"x\",\"type\":\"f32\",\"shape\":[4294967296,4294967296],\"bytes\":0}]}");
        QTest::newRow("unknown type")
            << raw("{\"payload\":4,\"tensors\":[{\"name\":\"x\",\"type\":\"u16\",\"shape\":[2],\"bytes\":4}]}", "abcd");
        QTest::newRow("negative dimension")
            << raw("{\"payload\":0,\"tensors\":[{\"name\":\"x\",\"type\":\"f32\",\"shape\":[-1],\"bytes\":0}]}");
    }
    void brokenMessages()
    {
        QFETCH(QByteArray, bytes);
        AiMessageReader r;
        r.feed(bytes);
        AiMessage out;
        QVERIFY(!r.next(&out));
        QVERIFY(!r.error().isEmpty());
        r.feed(raw("{}"));              // nothing is read after an error
        QVERIFY(!r.next(&out));
    }

    void encodeRefuses()
    {
        AiMessage m;
        QString error;
        m.tensors = {{"x", "f32", {2}, QByteArray(4, 'a')}};
        QVERIFY(m.encode(&error).isEmpty() && !error.isEmpty());
        m.tensors = QList<AiTensor>(65, AiTensor{"x", "f32", {0}, {}});
        QVERIFY(m.encode(&error).isEmpty() && !error.isEmpty());
        m.tensors.clear();
        m.header["x"] = QString(1024 * 1024, 'x');
        QVERIFY(m.encode(&error).isEmpty() && !error.isEmpty());
    }

    void names()
    {
        using namespace AiArchive;
        QVERIFY(isSafeName("a/lib/x.so"));
        QVERIFY(isSafeName("a/..x"));
        for (const char *bad : {"", "/etc/passwd", "../x", "a/../../x", "a/..", "a\\..\\x", "a\nb"})
            QVERIFY2(!isSafeName(bad), bad);
        QVERIFY(isSafeLink("a/lib/x.so", "x.so.1"));
        QVERIFY(isSafeLink("a/lib/x.so", "../y"));
        for (const char *bad : {"", "/etc/passwd", "../../../x", "b/../../../../x"})
            QVERIFY2(!isSafeLink("a/lib/x.so", bad), bad);
    }

    // `make` fills the archive with add(name, data) / link(name, target)
    void archives_data()
    {
        QTest::addColumn<QString>("make");
        QTest::addColumn<QStringList>("files");     // empty = refused
        const QString good = "add('p/lib/libx.so.1', b'x' * 300000); add('p/lib/other.so', b'o'); add('p/LICENSE', b'free');";
        QTest::newRow("good") << good << QStringList{"LICENSE", "libx.so.1"};
        QTest::newRow("absolute name") << good + "add('/tmp/libx.so.2', b'x')" << QStringList{};
        QTest::newRow("dot dot") << good + "add('p/../../lib/libx.so.2', b'x')" << QStringList{};
        QTest::newRow("dot dot, not even wanted") << good + "add('../evil', b'x')" << QStringList{};
        QTest::newRow("same file twice") << good + "add('q/lib/libx.so.1', b'x')" << QStringList{};
        QTest::newRow("too big") << good + "add('big', b'0' * 3000000)" << QStringList{};
        QTest::newRow("link out") << good + "link('p/lib/libx.so', '../../../etc/passwd')" << QStringList{};
        QTest::newRow("absolute link") << good + "link('p/lib/libx.so', '/etc/passwd')" << QStringList{};
    }
    void archives()
    {
        QFETCH(QString, make);
        QFETCH(QStringList, files);
        const QString head = QStringLiteral(
            "import io, sys, tarfile, zipfile, warnings\n"
            "warnings.simplefilter('ignore')\n"
            "path = sys.argv[1]\n"
            "if path.endswith('gz'):\n"
            "    a = tarfile.open(path, 'w:gz', format=tarfile.USTAR_FORMAT)\n"
            "    def add(name, data):\n"
            "        t = tarfile.TarInfo(name); t.size = len(data); a.addfile(t, io.BytesIO(data))\n"
            "    def link(name, target):\n"
            "        t = tarfile.TarInfo(name); t.type = tarfile.SYMTYPE; t.linkname = target; a.addfile(t)\n"
            "else:\n"
            "    a = zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED)\n"
            "    def add(name, data): a.writestr(name, data)\n"
            "    def link(name, target):\n"
            "        z = zipfile.ZipInfo(name); z.create_system = 3; z.external_attr = 0o120777 << 16; a.writestr(z, target)\n");
        for (const char *suffix : {"tar.gz", "zip"}) {
            QTemporaryDir dir;
            const QString archive = dir.filePath(QStringLiteral("a.") + suffix), to = dir.filePath("to");
            QVERIFY(QDir().mkpath(to));
            QVERIFY(python(head + make + "\na.close()", {archive}));
            auto r = AiArchive::extract(archive, to, {"*/lib/libx.so*", "*/LICENSE"}, 1000000);
            r.files.sort();
            QCOMPARE(r.files, files);
            QCOMPARE(r.error.isEmpty(), !files.isEmpty());
            if (files.isEmpty()) continue;
            QFile lib(to + "/libx.so.1");
            QVERIFY(lib.open(QIODevice::ReadOnly));
            QCOMPARE(lib.readAll(), QByteArray(300000, 'x'));
            QVERIFY(!QFile::exists(to + "/other.so"));

            // cut in the middle, and not an archive at all
            QFile f(archive);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.resize(f.size() / 2));
            f.close();
            QVERIFY(QDir().mkpath(to + "2"));
            QVERIFY(!AiArchive::extract(archive, to + "2", {"*"}, 1000000).error.isEmpty());
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("hello") == 5);
            f.close();
            QVERIFY(!AiArchive::extract(archive, to + "2", {"*"}, 1000000).error.isEmpty());
        }
    }

    void links()
    {
        QTemporaryDir dir;
        QVERIFY(python(QStringLiteral(
            "import sys, tarfile\na = tarfile.open(sys.argv[1], 'w:gz')\n"
            "t = tarfile.TarInfo('p/lib/libx.so'); t.type = tarfile.SYMTYPE; t.linkname = 'libx.so.1'; a.addfile(t)\na.close()"),
            {dir.filePath("a.tgz")}));
        const auto r = AiArchive::extract(dir.filePath("a.tgz"), dir.path(), {"*/lib/libx.so*"}, 1000);
        QCOMPARE(r.error, QString());
        QCOMPARE(QFileInfo(dir.filePath("libx.so")).symLinkTarget(), dir.filePath("libx.so.1"));
    }
};

QTEST_GUILESS_MAIN(TstAiModels)
#include "tst_aimodels.moc"
