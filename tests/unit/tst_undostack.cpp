// UndoStack (src/core/edit/UndoStack.*): the history entries keep their
// ORIGINAL creation timestamp across undo / redo moves (get_undo_history
// once showed the redo time for every step). Every timeline has its own
// history: stash / take on a switch, drop, clearAll on a project change.
#include <QElapsedTimer>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QtTest>

#include "core/edit/UndoStack.h"

class TstUndoStack : public QObject {
    Q_OBJECT
private:
    // "2 a:1 b:2" -> one track, clips a (v 1) and b (v 2); a bare word x = one clip "c" with v x.
    static QString st(const QString &spec)
    {
        QStringList clips;
        for (const QString &c : spec.split(' ', Qt::SkipEmptyParts)) {
            const QString id = c.contains(':') ? c.section(':', 0, 0) : "c", v = c.contains(':') ? c.section(':', 1) : c;
            clips << QString("{\"clipId\":\"%1\",\"trackId\":\"V1\",\"v\":\"%2\"}").arg(id, v);
        }
        return QString("{\"tracks\":[{\"trackId\":\"V1\",\"type\":\"video\"}],\"clips\":[%1]}").arg(clips.join(','));
    }
    static QString spec(const QString &state)
    {
        QStringList out;
        for (const QJsonValue &v : QJsonDocument::fromJson(state.toUtf8())["clips"].toArray())
            out << v["clipId"].toString() + ":" + v["v"].toString();
        return out.join(' ');
    }
    static void edit(UndoStack &s, const QString &before, const QString &label, const QString &after = "x")
    {
        s.begin(st(before));
        s.commit(label, st(after));
    }
    static QList<qint64> stamps(const QVariantList &entries)
    {
        QList<qint64> out;
        for (const QVariant &e : entries) out << e.toMap().value("ts").toLongLong();
        return out;
    }
private slots:
    void timestampsSurviveUndoRedo()
    {
        UndoStack s;
        edit(s, "s0", "A");
        QTest::qWait(30);
        edit(s, "s1", "B");
        QTest::qWait(30);
        edit(s, "s2", "C");
        const QList<qint64> orig = stamps(s.undoEntries());
        QCOMPARE(orig.size(), 3);
        QVERIFY(orig[0] < orig[1] && orig[1] < orig[2]);

        QTest::qWait(30);                              // any "now" stamp would differ by now
        QVERIFY(s.move(-1));
        QVERIFY(s.move(-1));
        QCOMPARE(stamps(s.undoEntries()), QList<qint64>{orig[0]});
        // redo list, oldest first: C (undone first) then B
        QCOMPARE(stamps(s.redoEntries()), (QList<qint64>{orig[2], orig[1]}));

        QVERIFY(s.move(1));
        QVERIFY(s.move(1));
        QCOMPARE(stamps(s.undoEntries()), orig);
        QCOMPARE(stamps(s.redoEntries()), QList<qint64>{});
        QCOMPARE(s.undoLabels(), (QStringList{"A", "B", "C"}));
    }
    // A step the caller does (the import of a timeline): no operations, known by its group.
    void marks()
    {
        UndoStack s;
        s.addMark("", "Import timeline", "import:1");
        s.addMark("tl2", "Import timeline", "import:1");
        edit(s, "s0", "A");
        QCOMPARE(s.undoLabels(), (QStringList{"Import timeline", "A"}));
        QCOMPARE(s.entriesOf("")[0].toMap()["group"].toString(), QString("import:1"));
        QCOMPARE(s.entriesOf("tl2").size(), 1);
        QVERIFY(s.move(-1));
        QCOMPARE(spec(s.stateAfter(st("s0"), -1)), spec(st("s0")));       // changes nothing by itself

        // waiting in another timeline: on top of its own redo steps, gone with a new edit, not in the file
        UndoStack o;
        edit(o, "s0", "B", "s1");
        QVERIFY(o.move(-1));
        QVERIFY(!o.takeRedoMark());
        o.addMark("", "Import timeline", "import:1", true);
        QCOMPARE(o.redoLabel(), QString("Import timeline"));
        QTemporaryDir dir;
        const QString f = dir.filePath("h.json");
        QVERIFY(o.saveFile(f, "", st("s0")));
        UndoStack back;
        QVERIFY(back.loadFile(f, "", st("s0")));
        QCOMPARE(back.redoLabels(), QStringList{"B"});
        QVERIFY(o.takeRedoMark());
        QCOMPARE(o.redoLabels(), QStringList{"B"});
        o.addMark("", "Import timeline", "import:1", true);
        edit(o, "s0", "C");
        QCOMPARE(o.redoCount(), 0);
    }
    void commitClearsRedoAndBumpsRevision()
    {
        UndoStack s;
        edit(s, "s0", "A");
        QVERIFY(s.move(-1));
        QCOMPARE(s.redoCount(), 1);
        const qint64 rev = s.revision();
        edit(s, "s0", "B");
        QCOMPARE(s.redoCount(), 0);
        QVERIFY(s.revision() > rev);
    }

    // ---- one history per timeline (stash / take on a switch)
    void switchKeepsEachHistory()
    {
        UndoStack s;
        edit(s, "a0", "A1");
        s.setAttribution("ai", "claude");
        edit(s, "a1", "A2", "a2");
        s.setAttribution("user", "");
        edit(s, "a2", "A3", "a3");
        QVERIFY(s.move(-1));
        const QVariantList undoA = s.undoEntries(), redoA = s.redoEntries();
        qint64 rev = s.revision();

        s.stash("tl1");
        s.take("tl2");
        QCOMPARE(s.undoCount(), 0);                    // tl2 has none yet
        QCOMPARE(s.redoCount(), 0);
        QVERIFY(s.revision() > rev);
        QCOMPARE(s.storedIds(), QStringList{"tl1"});
        edit(s, "b0", "B1");

        rev = s.revision();
        QSignalSpy spy(&s, &UndoStack::stacksChanged);
        s.stash("tl2");
        s.take("tl1");
        QVERIFY(!spy.isEmpty());
        QVERIFY(s.revision() > rev);
        QCOMPARE(s.undoEntries(), undoA);              // label, ts, source, clientName, order
        QCOMPARE(s.redoEntries(), redoA);
        QCOMPARE(s.undoEntries().last().toMap().value("clientName").toString(), QString("claude"));
        QCOMPARE(spec(s.stateAfter(st("a2"), -1)), QString("c:a1"));
        QCOMPARE(spec(s.stateAfter(st("a2"), 1)), QString("c:a3"));

        edit(s, "a2", "A4");                           // clears only tl1's redo
        s.stash("tl1");
        s.take("tl2");
        QCOMPARE(s.undoLabels(), QStringList{"B1"});
        QCOMPARE(spec(s.stateAfter(st("x"), -1)), QString("c:b0"));
    }
    void clearDropAndClearAll()
    {
        UndoStack s;
        edit(s, "a0", "A");
        s.stash("tl1");
        edit(s, "b0", "B");
        s.stash("tl2");
        edit(s, "c0", "C");
        s.clear();                                     // the active one only
        QCOMPARE(s.undoCount(), 0);
        QCOMPARE(s.storedIds(), (QStringList{"tl1", "tl2"}));
        s.drop("tl1");
        QCOMPARE(s.storedIds(), QStringList{"tl2"});
        s.take("tl1");
        QCOMPARE(s.undoCount(), 0);
        edit(s, "c0", "C");
        s.clearAll();                                  // another project: "tl2" must be empty there
        QCOMPARE(s.undoCount(), 0);
        QVERIFY(s.storedIds().isEmpty());
        s.take("tl2");
        QCOMPARE(s.undoCount(), 0);
    }
    void openScopeNeverCrossesASwitch()
    {
        UndoStack s;
        s.begin("a0");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("open edit scope dropped"));
        s.stash("tl1");
        QCOMPARE(s.depth(), 0);
        QVERIFY(s.pendingBefore().isEmpty());
        s.take("tl2");
        edit(s, "b0", "B");
        QCOMPARE(s.undoLabels(), QStringList{"B"});
        QCOMPARE(spec(s.stateAfter(st("x"), -1)), QString("c:b0"));
    }
    void settingsStepsCarryTheSettings()
    {
        UndoStack s;
        edit(s, "a0", "A", "a1");
        QVERIFY(s.settingsAfter(-1).isEmpty());
        QVERIFY(s.move(-1));
        s.setAttribution("ai", "claude");
        s.pushSettingsStep("", st("a0"), st("a5"), "big", "small", "Size");   // live: clears redo
        s.setAttribution("user", "");
        QCOMPARE(s.redoCount(), 0);
        QCOMPARE(s.undoLabels(), QStringList{"AI: Size"});
        QCOMPARE(s.settingsAfter(-1), QString("big"));
        QCOMPARE(spec(s.stateAfter(st("a5"), -1)), QString("c:a0"));
        s.pushSettingsStep("", st("a5"), st("a5"), "small", "tiny", "Size");  // settings only
        edit(s, "a5", "B", "a6");                      // a plain step never gets settings
        QVERIFY(s.settingsAfter(-1).isEmpty());
        QCOMPARE(s.settingsAfter(-3), QString("big")); // the oldest undone one decides
        QVERIFY(s.move(-3));
        QCOMPARE(s.settingsAfter(1), QString("small"));
        QCOMPARE(s.settingsAfter(3), QString("tiny"));
        QCOMPARE(spec(s.stateAfter(st("a0"), 3)), QString("c:a6"));

        s.pushSettingsStep("tl2", st("b0"), st("b0"), "wide", "tall", "Size"); // stored, had no history
        QCOMPARE(s.undoCount(), 0);
        QCOMPARE(s.storedIds(), QStringList{"tl2"});
        s.stash("tl1");
        s.take("tl2");
        QCOMPARE(s.settingsAfter(-1), QString("wide"));
    }
    void stepsOfOneGroupGoTogether()
    {
        UndoStack s;
        edit(s, "a0", "A", "a1");
        QCOMPARE(s.groupPlan(-1).value("groups").toInt(), 0);
        s.pushSettingsStep("tl2", st("b0"), st("b1"), "big", "small", "Size", "g1");
        s.pushSettingsStep("tl3", st("c0"), st("c0"), "big", "small", "Size");      // alone
        s.pushSettingsStep("", st("a1"), st("a2"), "big", "small", "Size", "g1");
        QVariantMap p = s.groupPlan(-1);
        QCOMPARE(p.value("groups").toInt(), 1);
        QCOMPARE(p.value("items").toList(), QVariantList{(QVariantMap{{"id", "tl2"}, {"steps", -1}})});
        QVERIFY(p.value("blocked").toList().isEmpty());
        QCOMPARE(spec(s.storedStateAfter("tl2", st("b1"), -1)), QString("c:b0"));
        QCOMPARE(s.storedSettingsAfter("tl2", -1), QString("big"));
        QVERIFY(s.move(-1) && s.moveStored("tl2", -1) && !s.moveStored("tl2", -1) && !s.moveStored("nope", -1));
        QCOMPARE(s.groupPlan(1).value("items").toList(), QVariantList{(QVariantMap{{"id", "tl2"}, {"steps", 1}})});
        QVERIFY(s.move(1) && s.moveStored("tl2", 1));
        s.stash("tl1");                                   // an edit in the other one since
        s.take("tl2");
        edit(s, "b1", "B", "b2");
        s.stash("tl2");
        s.take("tl1");
        p = s.groupPlan(-2);
        QVERIFY(p.value("items").toList().isEmpty());
        QCOMPARE(p.value("blocked").toList(), QVariantList{(QVariantMap{{"id", "tl2"}, {"label", "B"}})});
    }
    void storedHistoriesFollowRewriteAndLimit()
    {
        UndoStack s;
        for (int i = 0; i < 4; ++i) edit(s, QString("/old/%1").arg(i), QString::number(i), QString("/old/%1").arg(i + 1));
        QVERIFY(s.move(-1));
        s.stash("tl1");
        QJSEngine js;
        s.rewriteSnapshots(js.evaluate("(function(x) { return x.split('/old/').join('/new/') })"));
        s.setLimit(2);
        s.take("tl1");
        QCOMPARE(s.undoLabels(), (QStringList{"1", "2"}));
        QCOMPARE(spec(s.stateAfter(st("/new/3"), -1)), QString("c:/new/2"));
        QCOMPARE(spec(s.stateAfter(st("/new/3"), 1)), QString("c:/new/4"));
    }

    // ---- operations
    void operationsGoBothWays_data()
    {
        QTest::addColumn<QString>("before");
        QTest::addColumn<QString>("after");
        QTest::newRow("change") << "a:1 b:2 c:3" << "a:1 b:9 c:3";
        QTest::newRow("remove") << "a:1 b:2 c:3 d:4" << "b:2 d:4";
        QTest::newRow("add") << "b:2" << "a:1 b:2 c:3";
        QTest::newRow("split") << "a:1 b:2" << "b:2 a1:1 a2:1";
        QTest::newRow("order") << "a:1 b:2 c:3" << "c:3 a:1 b:2";
        QTest::newRow("all") << "a:1 b:2 c:3 d:4" << "e:5 d:4 a:7 f:6";
        QTest::newRow("empty") << "" << "a:1";
        QTest::newRow("nothing") << "a:1" << "a:1";
        QTest::newRow("quotes") << "a:{[,\\\"]}" << "a:]\\\\";
        QTest::newRow("repeated id") << "a:1 a:2" << "a:2 a:3";
    }
    void operationsGoBothWays()
    {
        QFETCH(QString, before);
        QFETCH(QString, after);
        UndoStack s;
        if (QByteArray(QTest::currentDataTag()) == "repeated id")
            QTest::ignoreMessage(QtWarningMsg, QRegularExpression("without a unique id"));
        edit(s, before, "E", after);
        const auto same = [](const QString &x, const QString &y) {
            return QJsonDocument::fromJson(x.toUtf8()) == QJsonDocument::fromJson(y.toUtf8()) && !x.isEmpty();
        };
        QVERIFY(same(s.stateAfter(st(after), -1), st(before)));
        QVERIFY(s.move(-1));
        QVERIFY(same(s.stateAfter(st(before), 1), st(after)));
    }
    void randomEditsUndoAndRedoInAnyJump()
    {
        QRandomGenerator rnd(42);
        UndoStack s;
        s.setLimit(500);
        QStringList now{"a:0", "b:0", "c:0"}, states{now.join(' ')};
        for (int i = 0; i < 200; ++i) {
            for (int k = rnd.bounded(1, 4); k > 0; --k) {
                const int what = rnd.bounded(4), at = now.isEmpty() ? 0 : rnd.bounded(int(now.size()));
                if (what == 0 || now.isEmpty()) now.insert(at, QString("n%1_%2:0").arg(i).arg(k));
                else if (what == 1) now.removeAt(at);
                else if (what == 2) now[at] = now[at].section(':', 0, 0) + ":" + QString::number(i);
                else now.move(at, rnd.bounded(int(now.size())));
            }
            edit(s, states.last(), "E", now.join(' '));
            states << now.join(' ');
        }
        int at = int(states.size()) - 1;
        for (int i = 0; i < 100; ++i) {
            const int to = rnd.bounded(int(states.size()));
            if (to == at) continue;
            QCOMPARE(spec(s.stateAfter(st(states[at]), to - at)), states[to]);
            QVERIFY(s.move(to - at));
            at = to;
        }
        QVERIFY(s.stateAfter(st(states[at]), -at - 1).isEmpty());   // more than there is
        QVERIFY(!s.move(-at - 1));
    }
    void onlyTheChangeIsStored()
    {
        QStringList clips;
        for (int i = 0; i < 2000; ++i) clips << QString("c%1:%2").arg(i).arg(QString(400, 'x'));
        const QString before = clips.join(' ');
        clips[1000] = "c1000:y";
        UndoStack s;
        QElapsedTimer t;
        t.start();
        for (int i = 0; i < 10; ++i) edit(s, before, "E", clips.join(' '));
        qInfo() << "10 commits of a 2000-clip timeline," << st(before).size() / 1000 << "k characters:" << t.elapsed() << "ms,"
                << s.storedBytes() << "bytes";
        QVERIFY(s.storedBytes() < 10 * 1000);
        // a value changed outside any step survives an undo of another clip
        clips[5] = "c5:later";
        const QStringList back = spec(s.stateAfter(st(clips.join(' ')), -1)).split(' ');
        QCOMPARE(back[5], QString("c5:later"));
        QCOMPARE(back[1000], before.split(' ')[1000]);
    }
};

QTEST_MAIN(TstUndoStack)
#include "tst_undostack.moc"
