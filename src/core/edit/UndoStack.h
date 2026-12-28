#ifndef UNDOSTACK_H
#define UNDOSTACK_H

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>
#include <QJSValue>

// Undo/redo history of the timeline (one instance per TimelinePanel, QML type
// "UndoHistory"). An entry stores the OPERATION, not the timeline:
//
//   - commit() compares the state before and after the edit (the JSON strings
//     TimelinePanel.serializeTimelineState() returns) and keeps only what
//     changed, both ways: removed / added rows with their place, changed
//     fields as from + to, a changed order. No edit has to describe its own
//     inverse;
//   - undo / redo apply that to the CURRENT state (stateAfter()); QML restores
//     the result. What an operation did not touch stays as it is;
//   - begin()/commit()/abort() nest (undoDepth); only the outermost commit
//     pushes an entry, and a commit always clears the redo stack;
//   - both stacks are capped at `limit` (oldest entries drop first).
//
// Every entry records who made it
// (source "user" | "ai" + the AI client's name; an "ai" commit gets an
// "AI: " label prefix), and `revision` changes on every commit, undo,
// redo and history reset (project load / new project), so a caller can
// tell whether the timeline changed since it last looked.
//
// The live stacks are the ACTIVE timeline's. The other timelines' histories
// wait in here under their timeline id (stash() / take() on a switch); they
// never reach the project file (saveFile() / loadFile() keep them beside it).
class UndoStack : public QObject {
    Q_OBJECT
    Q_PROPERTY(int undoCount READ undoCount NOTIFY stacksChanged)
    Q_PROPERTY(int redoCount READ redoCount NOTIFY stacksChanged)
    Q_PROPERTY(QString undoLabel READ undoLabel NOTIFY stacksChanged)
    Q_PROPERTY(QString redoLabel READ redoLabel NOTIFY stacksChanged)
    Q_PROPERTY(int depth READ depth NOTIFY depthChanged)
    Q_PROPERTY(QString pendingBefore READ pendingBefore NOTIFY depthChanged)
    Q_PROPERTY(int limit READ limit WRITE setLimit NOTIFY limitChanged)
    Q_PROPERTY(qint64 revision READ revision NOTIFY revisionChanged)

public:
    struct Entry {
        QByteArray ops;       // qCompress()ed JSON, see diffStates()
        QString label;
        qint64 ts = 0;
        QString source;       // "user" | "ai"
        QString clientName;   // AI client ("" for user edits)
        QString settingsFrom; // timeline settings JSON before / after ("" = the step does not touch them)
        QString settingsTo;
        QString group;        // steps of several timelines made at once share it ("" = alone)
    };

    explicit UndoStack(QObject *parent = nullptr);

    int undoCount() const { return int(m_undo.size()); }
    int redoCount() const { return int(m_redo.size()); }
    QString undoLabel() const { return m_undo.isEmpty() ? QString() : m_undo.last().label; }
    QString redoLabel() const { return m_redo.isEmpty() ? QString() : m_redo.last().label; }
    int depth() const { return m_depth; }
    QString pendingBefore() const { return m_pendingBefore; }
    int limit() const { return m_limit; }
    void setLimit(int limit);
    qint64 revision() const { return m_revision; }

    // Opens an edit scope. beforeState is only used for the OUTERMOST
    // scope (pass "" for a nested one - the JS wrapper only serializes
    // when depth === 0). Returns true when this opened the outermost scope.
    Q_INVOKABLE bool begin(const QString &beforeState);
    // Drops a leaked scope (beginUndoableGesture()'s self-heal).
    Q_INVOKABLE void resetScope();
    // afterState: only needed for the OUTERMOST scope (depth === 1).
    Q_INVOKABLE void commit(const QString &label, const QString &afterState);
    Q_INVOKABLE void abort();

    // Moving through the history, in two halves around the QML restore.
    // steps < 0: undo that many, > 0: redo that many. stateAfter() is the
    // state to restore ("" = not possible), settingsAfter() the timeline
    // settings to restore with it ("" = none of the steps touches them); only
    // after the restore succeeded move() moves the entries over.
    Q_INVOKABLE QString stateAfter(const QString &currentState, int steps) const;
    Q_INVOKABLE QString settingsAfter(int steps) const;
    Q_INVOKABLE bool move(int steps);

    // One finished step that also changes the timeline's settings (canvas
    // size, frame rate, clip fitting). storedId "" = the live history, else
    // that stored timeline's (created when it has none).
    Q_INVOKABLE void pushSettingsStep(const QString &storedId, const QString &beforeState, const QString &afterState,
                                      const QString &beforeSettings, const QString &afterSettings, const QString &label,
                                      const QString &group = QString());

    // A step without operations: what it stands for is done by the caller, who
    // knows it by its `group` (entriesOf()). TimelineStore: "import:...", the
    // import of a timeline. Undoing it takes the timeline away, so the redo step
    // waits in another one's history (redo = true); takeRedoMark() removes that
    // one again. saveFile() leaves a waiting one out: what it brings back is
    // only in memory.
    Q_INVOKABLE void addMark(const QString &storedId, const QString &label, const QString &group, bool redo = false);
    Q_INVOKABLE bool takeRedoMark();
    // An edit outside the timeline, as a step of the open one: without
    // operations too, `group` = "bin:" + the move (ProjectBinModel::itemsMoved()) or
    // "mask:" + the clicks before and after (MaskTask.qml; not saved with the history).
    // Unlike the above it goes both ways like any other step, by itself.
    Q_INVOKABLE void pushOutside(const QString &label, const QString &group);

    // Steps with a group go together: what moving the live history by `steps`
    // takes along in the stored ones. {groups: how many of the steps have one,
    // items: [{id, steps}], blocked: [{id, label}]} - blocked: that timeline
    // has a newer step (label) on top of the group's.
    Q_INVOKABLE QVariantMap groupPlan(int steps) const;
    // stateAfter() / settingsAfter() / move() of a stored history.
    Q_INVOKABLE QString storedStateAfter(const QString &storedId, const QString &currentState, int steps) const;
    Q_INVOKABLE QString storedSettingsAfter(const QString &storedId, int steps) const;
    Q_INVOKABLE bool moveStored(const QString &storedId, int steps);

    // The steps of a timeline ("" = the live one), oldest first, the undone
    // ones after the done ones: [{label, ts, source, clientName, undone, group}].
    Q_INVOKABLE QVariantList entriesOf(const QString &storedId) const;

    // Keeping the history after exit: one file per timeline. `state` is the
    // timeline the history belongs to; loadFile() takes a file only when it
    // was written for exactly this state (waveform paths aside). A history
    // without steps writes no file. storedId as above.
    Q_INVOKABLE bool saveFile(const QString &path, const QString &storedId, const QString &state) const;
    Q_INVOKABLE bool loadFile(const QString &path, const QString &storedId, const QString &state);

    // What the operations of all timelines take (bytes).
    Q_INVOKABLE double storedBytes() const;

    // Empties the live (active timeline's) stacks and any open scope.
    Q_INVOKABLE void clear();

    // Project switch / load: clear() + every stored history. Timeline ids
    // repeat between projects ("tl1"), so none may survive.
    Q_INVOKABLE void clearAll();

    // Timeline switch: stash() moves the live stacks away under the leaving
    // timeline's id (the live ones are empty then, a leaked open scope is
    // dropped), take() makes the stored history of `id` the live one (empty
    // when there is none). drop() forgets a stored history.
    Q_INVOKABLE void stash(const QString &id);
    Q_INVOKABLE void take(const QString &id);
    Q_INVOKABLE void drop(const QString &id);
    // Ids with a stored, non-empty history (never the active timeline's).
    Q_INVOKABLE QStringList storedIds() const;

    // Rewrites every operation's JSON (both stacks, the open scope's before-
    // state, the other timelines' stored histories) through fn(string) -> string. Used by Save As
    // (waveform cache prefix) and media relink; keeps depth, order and
    // labels exactly.
    Q_INVOKABLE void rewriteSnapshots(const QJSValue &fn);

    // A non-undoable change of the timeline content (e.g. media relink).
    Q_INVOKABLE void bumpRevision();

    Q_INVOKABLE QStringList undoLabels() const;   // oldest first
    Q_INVOKABLE QStringList redoLabels() const;   // oldest first
    // [{label, ts, source, clientName}] oldest first, no snapshots.
    Q_INVOKABLE QVariantList undoEntries() const;
    Q_INVOKABLE QVariantList redoEntries() const;

    // Attribution of the commits made while it is set (EditCommands sets it
    // around a call it makes on behalf of an AI client). Not exposed to
    // QML: QML edits are always the user's.
    void setAttribution(const QString &source, const QString &clientName);
    QString attributionSource() const { return m_source; }
    QString attributionClient() const { return m_client; }

    // Revision at which the last commit (not undo/redo) happened.
    qint64 lastCommitRevision() const { return m_lastCommitRevision; }

signals:
    void stacksChanged();
    void depthChanged();
    void limitChanged();
    void revisionChanged();
    // One undo entry was committed (label already "AI: "-prefixed).
    void committed(const QString &label, const QString &source, const QString &clientName);

private:
    void trim(QVector<Entry> &stack);
    Entry makeEntry(const QString &before, const QString &after, const QString &label) const;
    void bump();
    static QString stateAfterOf(const QVector<Entry> &stack, const QString &currentState, int steps);
    static QString settingsAfterOf(const QVector<Entry> &stack, int steps);
    static QVariantList entriesToVariant(const QVector<Entry> &stack);

    struct History {
        QVector<Entry> undo;
        QVector<Entry> redo;
    };

    QVector<Entry> m_undo;   // oldest first
    QVector<Entry> m_redo;
    QHash<QString, History> m_stored;   // timeline id -> history (not the active one)
    QString m_pendingBefore;
    int m_depth = 0;
    int m_limit = 50;
    qint64 m_revision = 0;
    qint64 m_lastCommitRevision = -1;
    QString m_source = QStringLiteral("user");
    QString m_client;
};

#endif // UNDOSTACK_H
