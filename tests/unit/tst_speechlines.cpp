// SpeechLines: words -> lines, subtitle files.
#include "core/speech/SpeechLines.h"
#include <QtTest>

class TestSpeechLines : public QObject {
    Q_OBJECT
    static QList<SpeechWord> words(const QString &text, double start = 0, double each = 0.3)
    {
        QList<SpeechWord> w;
        for (const QString &t : text.split(QLatin1Char(' '))) { w << SpeechWord{t, start, start + each}; start += each; }
        return w;
    }
    static QStringList texts(const QList<SpeechLine> &l) { QStringList out; for (const SpeechLine &x : l) out << x.text; return out; }
private slots:
    void sentences()
    {
        QCOMPARE(texts(SpeechLines::make(words("We are at the top. Look at that big view!"))), QStringList({"We are at the top.", "Look at that big view!"}));
        // a very short one stays with the next
        QCOMPARE(texts(SpeechLines::make(words("Yes. We are at the top."))), QStringList({"Yes. We are at the top."}));
        QVERIFY(SpeechLines::make({}).isEmpty());
    }
    void pause()
    {
        const auto l = SpeechLines::make(words("we go on") + words("and stop here", 3));
        QCOMPARE(texts(l), QStringList({"we go on", "and stop here"}));
        QCOMPARE(l[1].start, 3.0);
        QVERIFY(qAbs(l[0].end - 0.9) < 1e-9);
    }
    void longOnes()
    {
        const auto w = words("one two three four five six seven eight nine ten, eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen twenty", 0, 0.5);
        const auto l = SpeechLines::make(w);
        QVERIFY(l.size() >= 2);
        QVERIFY(texts(l).contains("one two three four five six seven eight nine ten,"));
        QStringList all;
        for (int i = 0; i < l.size(); ++i) {
            QVERIFY(l[i].text.size() <= 84 && l[i].end - l[i].start <= 7.0001);
            if (i) QVERIFY(l[i].start >= l[i - 1].end - 1e-9);
            all << l[i].text;
        }
        QStringList want;
        for (const auto &x : w) want << x.text;
        QCOMPARE(all.join(' '), want.join(' '));        // nothing lost
    }
    void subtitles()
    {
        QString e;
        // overlapping as YouTube has them, two rows, tags, Windows line ends
        auto l = SpeechLines::parse("\xEF\xBB\xBF" "1\r\n00:00:03,159 --> 00:00:07,520\r\n<i>First</i>\r\nrow\r\n\r\n2\r\n00:00:05,960 --> 00:00:09,599\r\nSecond &amp; last\r\n", &e);
        QCOMPARE(texts(l), QStringList({"First row", "Second & last"}));
        QCOMPARE(l[0].end, 5.96);
        QVERIFY(e.isEmpty());
        l = SpeechLines::parse("WEBVTT\n\nNOTE x\n\n01:02.500 --> 01:04.000 align:start\nHello\n", &e);
        QCOMPARE(texts(l), QStringList({"Hello"}));
        QCOMPARE(l[0].start, 62.5);
        // no empty line between two, a line that is a number
        l = SpeechLines::parse("1\n00:00:01,000 --> 00:00:02,000\n2024\n2\n00:00:03,000 --> 00:00:04,000\nb\n", &e);
        QCOMPARE(texts(l), QStringList({"2024", "b"}));
        QVERIFY(SpeechLines::parse("just a text\n", &e).isEmpty());
        QVERIFY(!e.isEmpty());
    }
    void thereAndBack()
    {
        const QList<SpeechLine> l{{0, 1.234, "a", false}, {3725.5, 3726, QString::fromUtf8("árvíztűrő"), true}};
        const QByteArray s = SpeechLines::toSrt(l);
        QVERIFY(s.contains("01:02:05,500 --> 01:02:06,000"));
        const auto b = SpeechLines::parse(s, nullptr);
        QCOMPARE(texts(b), texts(l));
        QCOMPARE(b[0].end, 1.234);
    }
};
QTEST_APPLESS_MAIN(TestSpeechLines)
#include "tst_speechlines.moc"
