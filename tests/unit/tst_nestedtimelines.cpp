// Timelines inside timelines (src/ui/editing/NestedTimelines.js): who uses whom,
// what may go into what. The cases are JavaScript (nestedtimelines_cases.js), run
// against the very file the app loads.
#include <QJSEngine>
#include <QJSValue>
#include <QtTest>

class TstNestedTimelines : public QObject {
    Q_OBJECT
    QJSEngine m_js;

    static QString source(const QString &relative)
    {
        QFile f(QStringLiteral(GCS_SOURCE_DIR) + "/" + relative);
        if (!f.open(QIODevice::ReadOnly)) return {};
        QString text = QString::fromUtf8(f.readAll());
        return text.replace(".pragma library", "");
    }

    QString run(const QString &call)
    {
        const QJSValue v = m_js.evaluate(call);
        return v.isError() ? "exception: " + v.toString() + " line " + v.property("lineNumber").toString()
                           : v.toString();
    }

private slots:
    void initTestCase()
    {
        for (const char *file : {"src/ui/editing/NestedTimelines.js", "tests/unit/nestedtimelines_cases.js"}) {
            const QString text = source(file);
            QVERIFY2(!text.isEmpty(), file);
            const QJSValue v = m_js.evaluate(text, file);
            QVERIFY2(!v.isError(), qPrintable(v.toString() + " line " + v.property("lineNumber").toString()));
        }
    }
    void table_data()
    {
        QTest::addColumn<QString>("name");
        const QStringList names = run("Object.keys(cases).join(',')").split(',');
        for (const QString &n : names) QTest::newRow(qPrintable(n)) << n;
    }
    void table()
    {
        QFETCH(QString, name);
        QCOMPARE(run("cases['" + name + "']()"), QString());
    }
};

QTEST_GUILESS_MAIN(TstNestedTimelines)
#include "tst_nestedtimelines.moc"
