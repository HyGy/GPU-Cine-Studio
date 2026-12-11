// UndoStack (src/core/edit/UndoStack.*): the history entries keep their
// ORIGINAL creation timestamp across undo / redo moves (get_undo_history
// once showed the redo time for every step).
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
};

QTEST_MAIN(TstUndoStack)
#include "tst_undostack.moc"
