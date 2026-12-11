#ifndef EDITCOMMANDS_H
#define EDITCOMMANDS_H

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QJsonObject>
#include <QJsonArray>
#include <QVariant>
#include <QVariantMap>
#include <optional>

class UndoStack;

// Who an edit is made for. "ai" edits get an "AI: " undo label prefix and
// carry the client's name in their undo entry (UndoStack).
struct EditContext {
    QString source = QStringLiteral("user");   // "user" | "ai"
    QString clientName;
};

// Typed C++ front-end for the timeline's edit operations (QML singleton
// "Edit"). Phase 1a of the MCP plan: the timeline model and every edit
// algorithm still live in TimelinePanel.qml; each method here validates its
// arguments against a snapshot of the model, refuses while the timeline is
// busy (busyReason()), and then calls exactly ONE named TimelinePanel JS
// function through QMetaObject::invokeMethod (a fixed list - never eval).
// The JS function does what the matching UI action does, so behaviour,
// undo steps and engine rebuilds are identical to the UI's.
//
// Every method returns a JSON result:
//   ok: true  -> applied (false = nothing changed), revision (UndoStack),
//                undoLabel (only when the call committed an undo step),
//                created/removed/changed: {clips: [...], tracks: [...]}
//                (diff of the model before/after), warnings: [...],
//                plus per-method fields
//   ok: false -> error: {code, message[, details]}; nothing was changed.
//                codes: no_project, busy (details.reason, retryAfterMs),
//                not_found, invalid_argument, track_locked, conflict,
//                engine_error
// Everything runs synchronously on the GUI thread; the GES rebuild the edit
// triggers (setClips) finishes asynchronously as it does for UI edits.
class EditCommands : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool attached READ attached NOTIFY attachedChanged)

public:
    explicit EditCommands(QObject *parent = nullptr);

    // EditingWorkspace.qml calls this once its TimelinePanel exists.
    Q_INVOKABLE void attachTimeline(QObject *timelinePanel, QObject *workspace);
    bool attached() const { return !m_panel.isNull(); }

    UndoStack *undoStack() const;
    // "" when edits are allowed; otherwise a short machine-readable reason.
    Q_INVOKABLE QString busyReason() const;
    qint64 revision() const;

    // --- effects ---
    QJsonObject setClipEffects(const QString &clipId, const QJsonArray &effects,
                               const QString &label, const EditContext &ctx = {});
    QJsonObject addEffect(const QStringList &clipIds, const QJsonObject &preset,
                          const EditContext &ctx = {});
    QJsonObject setEffectParams(const QString &clipId, const QString &effectId,
                                const QJsonObject &params, const QString &label,
                                const EditContext &ctx = {});
    QJsonObject setEffectEnabled(const QString &clipId, const QString &effectId, bool enabled,
                                 const EditContext &ctx = {});
    QJsonObject removeEffect(const QString &clipId, const QString &effectId,
                             const EditContext &ctx = {});

    // --- clips ---
    // ripple / rippleAllTracks unset = the toolbar's current modes.
    QJsonObject deleteClips(const QStringList &clipIds, std::optional<bool> ripple,
                            std::optional<bool> rippleAllTracks, const EditContext &ctx = {});
    // atSeconds < 0 = the playhead. Exactly one of clipIds / trackId /
    // allTracks selects the targets (each clip + its linked partner when
    // atSeconds is inside it too, as S does).
    QJsonObject splitClips(double atSeconds, const QStringList &clipIds, const QString &trackId,
                           bool allTracks, const EditContext &ctx = {});
    // Q ("start") / W ("end") exactly as the keys: at the playhead, on the
    // active track or all tracks (Split All mode), current ripple mode.
    QJsonObject trimToPlayhead(const QString &side, const EditContext &ctx = {});

    // --- tracks ---
    QJsonObject addTrack(const QString &type, const QString &name, const EditContext &ctx = {});
    // includeLinked: also every track linked to them through clip links
    // (TimelinePanel.linkedTrackClosure(), what the "- Del" dialog deletes).
    QJsonObject deleteTracks(const QStringList &trackIds, bool includeLinked,
                             const EditContext &ctx = {});
    // property: volume | pan | muted | solo | hidden
    QJsonObject setTrackProperty(const QString &trackId, const QString &property,
                                 const QJsonValue &value, const EditContext &ctx = {});

    // --- history ---
    QJsonObject undo(const QString &expectLabel, const EditContext &ctx = {});
    QJsonObject redo(const QString &expectLabel, const EditContext &ctx = {});

    static QJsonObject error(const QString &code, const QString &message,
                             const QJsonObject &details = {});

    // --- read access for the MCP read tools (src/core/ai/TimelineQueries) ---
    // The model as serializeTimelineState() returns it: {tracks: [...],
    // clips: [...]} (empty when no timeline). Never changes anything.
    QJsonObject timelineState() const;
    QObject *timelinePanel() const { return m_panel.data(); }
    QObject *workspace() const { return m_workspace.data(); }
    // EffectBrowserPanel.qml's preset catalog (its `categories`), handed
    // over once at creation (list_effect_types).
    Q_INVOKABLE void setEffectCatalog(const QVariant &categories);
    QJsonArray effectCatalog() const { return m_effectCatalog; }

signals:
    void attachedChanged();
    // After every call that changed the timeline (for the live view / AI log).
    void edited(const QJsonObject &result, const QString &source, const QString &clientName);

private:
    struct Snapshot {
        QString raw;
        QJsonArray tracks;
        QJsonArray clips;
        int trackRow(const QString &trackId) const;
        QJsonObject track(const QString &trackId) const;
        QJsonObject clip(const QString &clipId) const;
    };

    bool invoke(const char *fn, QVariant *ret, const QVariantList &args) const;
    Snapshot snapshot() const;
    // no_project / busy error, or an empty object when edits are allowed.
    QJsonObject guard() const;
    // Runs fn(args) with ctx's attribution and builds the result from the
    // model diff. `ret` receives fn's return value.
    QJsonObject run(const char *fn, const QVariantList &args, const EditContext &ctx,
                    const Snapshot &before, QVariant *ret = nullptr);
    QJsonObject historyStep(bool isUndo, const QString &expectLabel, const EditContext &ctx);
    static QVariant plain(const QVariant &v);   // QJSValue -> plain QVariant

    QPointer<QObject> m_panel;
    QPointer<QObject> m_workspace;
    QJsonArray m_effectCatalog;
};

#endif // EDITCOMMANDS_H
