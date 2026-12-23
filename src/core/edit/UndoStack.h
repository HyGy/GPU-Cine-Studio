#ifndef UNDOSTACK_H
#define UNDOSTACK_H

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>
#include <QJSValue>

// Snapshot-based undo/redo history of the timeline (one instance per
// TimelinePanel, QML type "UndoHistory"). Takes over the JS arrays and
// counters TimelinePanel.qml used to hold, with IDENTICAL semantics:
//
//   - an entry is the full BEFORE-state of an edit (the JSON string
//     TimelinePanel.serializeTimelineState() returns) plus its label;
//   - begin()/commit()/abort() nest (undoDepth); only the outermost commit
//     pushes an entry, and a commit always clears the redo stack;
//   - both stacks are capped at `limit` (oldest entries drop first).
//
// It only stores strings: serializing and restoring the timeline stay in
// QML (TimelinePanel's beginUndoableEdit()/undo()/redo() wrappers keep
// their old JS signatures and call in here).
//
// New compared to the JS version: every entry records who made it
// (source "user" | "ai" + the AI client's name; an "ai" commit gets an
// "AI: " label prefix), and `revision` changes on every commit, undo,
// redo and history reset (project load / new project), so a caller can
// tell whether the timeline changed since it last looked.
//
// The live stacks are the ACTIVE timeline's. The other timelines' histories
// wait in here under their timeline id (stash() / take() on a switch); they
// live only for this run and never reach the project file.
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
        QString state;
        QString label;
        qint64 ts = 0;
        QString source;       // "user" | "ai"
        QString clientName;   // AI client ("" for user edits)
        QString settings;     // timeline settings JSON to restore with the state ("" = the step does not touch them)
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
    Q_INVOKABLE void commit(const QString &label);
    Q_INVOKABLE void abort();

    // undo()/redo() in two halves around the QML restore: peek the state
    // to restore, and only after restoreTimelineState() succeeded move the
    // entry to the other stack (afterState = the state just replaced).
    Q_INVOKABLE QString peekUndoState() const { return m_undo.isEmpty() ? QString() : m_undo.last().state; }
    Q_INVOKABLE QString peekRedoState() const { return m_redo.isEmpty() ? QString() : m_redo.last().state; }
    Q_INVOKABLE QString peekUndoSettings() const { return m_undo.isEmpty() ? QString() : m_undo.last().settings; }
    Q_INVOKABLE QString peekRedoSettings() const { return m_redo.isEmpty() ? QString() : m_redo.last().settings; }
    // afterSettings: the settings just replaced, for a step that has settings.
    Q_INVOKABLE bool completeUndo(const QString &afterState, const QString &afterSettings = QString());
    Q_INVOKABLE bool completeRedo(const QString &afterState, const QString &afterSettings = QString());

    // One finished step that also changes the timeline's settings (canvas
    // size, frame rate, clip fitting). storedId "" = the live history, else
    // that stored timeline's (created when it has none).
    Q_INVOKABLE void pushSettingsStep(const QString &storedId, const QString &beforeState,
                                      const QString &beforeSettings, const QString &label);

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

    // Rewrites every snapshot (both stacks, the open scope's before-state,
    // the other timelines' stored histories) through fn(string) -> string. Used by Save As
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
    Entry makeEntry(const QString &state, const QString &label) const;
    void bump();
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
