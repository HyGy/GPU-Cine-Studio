// UndoStack (src/core/edit/UndoStack.*): the history entries keep their
// ORIGINAL creation timestamp across undo / redo moves (get_undo_history
// once showed the redo time for every step). Every timeline has its own
// history: stash / take on a switch, drop, clearAll on a project change.
#include <QJSEngine>
#include <QtTest>

#include "core/edit/UndoStack.h"

class TstUndoStack : public QObject {
    Q_OBJECT
private:
    static void edit(UndoStack &s, const QString &before, const QString &label)
    {
        s.begin(before);
        s.commit(label);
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
        QVERIFY(s.completeUndo("s3"));
        QVERIFY(s.completeUndo("s2"));
        QCOMPARE(stamps(s.undoEntries()), QList<qint64>{orig[0]});
        // redo list, oldest first: C (undone first) then B
        QCOMPARE(stamps(s.redoEntries()), (QList<qint64>{orig[2], orig[1]}));

        QVERIFY(s.completeRedo("s1"));
        QVERIFY(s.completeRedo("s0"));
        QCOMPARE(stamps(s.undoEntries()), orig);
        QCOMPARE(stamps(s.redoEntries()), QList<qint64>{});
        QCOMPARE(s.undoLabels(), (QStringList{"A", "B", "C"}));
    }
    void snapshotsStillSwapped()
    {
        UndoStack s;
        edit(s, "before", "A");
        QCOMPARE(s.peekUndoState(), QString("before"));
        QVERIFY(s.completeUndo("after"));
        QCOMPARE(s.peekRedoState(), QString("after"));
        QVERIFY(s.completeRedo("before2"));
        QCOMPARE(s.peekUndoState(), QString("before2"));
    }
    void commitClearsRedoAndBumpsRevision()
    {
        UndoStack s;
        edit(s, "s0", "A");
        QVERIFY(s.completeUndo("s1"));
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
        edit(s, "a1", "A2");
        s.setAttribution("user", "");
        edit(s, "a2", "A3");
        QVERIFY(s.completeUndo("a3"));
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
        QCOMPARE(s.peekUndoState(), QString("a1"));
        QCOMPARE(s.peekRedoState(), QString("a3"));

        edit(s, "a2", "A4");                           // clears only tl1's redo
        s.stash("tl1");
        s.take("tl2");
        QCOMPARE(s.undoLabels(), QStringList{"B1"});
        QCOMPARE(s.peekUndoState(), QString("b0"));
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
        QCOMPARE(s.peekUndoState(), QString("b0"));
    }
    void settingsStepsCarryTheSettings()
    {
        UndoStack s;
        edit(s, "a0", "A");
        QVERIFY(s.peekUndoSettings().isEmpty());
        QVERIFY(s.completeUndo("a1"));
        s.setAttribution("ai", "claude");
        s.pushSettingsStep("", "a0", "big", "Size");   // live: clears redo
        s.setAttribution("user", "");
        QCOMPARE(s.redoCount(), 0);
        QCOMPARE(s.undoLabels(), QStringList{"AI: Size"});
        QCOMPARE(s.peekUndoSettings(), QString("big"));
        QVERIFY(s.completeUndo("a2", "small"));
        QCOMPARE(s.peekRedoSettings(), QString("small"));
        QVERIFY(s.completeRedo("a0", "big"));
        QCOMPARE(s.peekUndoSettings(), QString("big"));

        edit(s, "a3", "B");                            // a plain step never gets settings
        QVERIFY(s.completeUndo("a4", "x"));
        QVERIFY(s.peekRedoSettings().isEmpty());

        s.pushSettingsStep("tl2", "b0", "wide", "Size"); // stored, had no history
        QCOMPARE(s.undoLabels(), QStringList{"AI: Size"});
        QCOMPARE(s.storedIds(), QStringList{"tl2"});
        s.stash("tl1");
        s.take("tl2");
        QCOMPARE(s.peekUndoState(), QString("b0"));
        QCOMPARE(s.peekUndoSettings(), QString("wide"));
    }
    void storedHistoriesFollowRewriteAndLimit()
    {
        UndoStack s;
        for (int i = 0; i < 4; ++i) edit(s, QString("/old/%1").arg(i), QString::number(i));
        QVERIFY(s.completeUndo("/old/after"));
        s.stash("tl1");
        QJSEngine js;
        s.rewriteSnapshots(js.evaluate("(function(x) { return x.replace('/old/', '/new/') })"));
        s.setLimit(2);
        s.take("tl1");
        QCOMPARE(s.undoLabels(), (QStringList{"1", "2"}));
        QCOMPARE(s.peekUndoState(), QString("/new/2"));
        QCOMPARE(s.peekRedoState(), QString("/new/after"));
    }
};

QTEST_MAIN(TstUndoStack)
#include "tst_undostack.moc"
