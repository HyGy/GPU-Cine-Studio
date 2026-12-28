#ifndef EDITCOMMANDS_H
#define EDITCOMMANDS_H

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QJsonObject>
#include <QJsonArray>
#include <QList>
#include <QVariant>
#include <QVariantList>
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
    // The clip's Colour-tab grade (ClipEffects.h): `grade` = {enabled?, nodes:[...]}
    // or null/empty nodes = remove it. Validated with the checkEffectList grade
    // rules, one undo step (label default "Edit grade"). The effect list is untouched.
    QJsonObject setClipGrade(const QString &clipId, const QJsonValue &grade, const QString &label,
                             const EditContext &ctx = {});
    // The same grade on several clips (a Gallery still's): one undo step.
    QJsonObject setClipsGrade(const QStringList &clipIds, const QJsonObject &grade, const QString &label,
                              const EditContext &ctx = {});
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
    // Transitions, through the panel's own functions (the right clip slides, the
    // in and out points stay). toClipId: "" or the clip that has to be the right
    // one. o: duration (seconds) / type / border / invert, only what is given.
    QJsonObject addTransition(const QString &clipId, const QString &toClipId, const QJsonObject &o, const EditContext &ctx);
    QJsonObject setTransition(const QString &clipId, const QJsonObject &o, const EditContext &ctx);
    QJsonObject removeTransition(const QString &clipId, const EditContext &ctx);
    // Subtitle tracks (SubtitleStore.command) and transcripts (TranscriptCommands.run).
    QJsonObject subtitles(const QJsonObject &o, const EditContext &ctx);
    QJsonObject subtitlesOf(const QJsonObject &o) const;    // {trackId?, from_s?, to_s?}
    QJsonObject transcripts(const QJsonObject &o) const;
    // Q ("start") / W ("end") exactly as the keys: at the playhead, on the
    // active track or all tracks (Split All mode), current ripple mode.
    // How fast the clips' media runs (1 = as recorded), their linked halves too; ripple:
    // the clips behind move (not given: the toolbar's setting).
    QJsonObject setClipSpeed(const QStringList &clipIds, double speed, std::optional<bool> ripple, const EditContext &ctx = {});
    // The first clip starts at startSeconds (and goes to trackId, "" = stays); the others
    // and what is tied to them keep their distance. Only into free space.
    QJsonObject moveClips(const QStringList &clipIds, std::optional<double> startSeconds, const QString &trackId, const EditContext &ctx = {});
    // One edge ("start" / "end") goes to a second of the timeline.
    QJsonObject trimClip(const QString &clipId, const QString &side, double atSeconds, std::optional<bool> ripple, const EditContext &ctx = {});
    QJsonObject trimToPlayhead(const QString &side, const EditContext &ctx = {});

    // Places a Project Bin item on EMPTY timeline space as ONE undo step
    // ("Add clip"): a linked V+A pair for video media with audio (as the
    // drag-and-drop does), a single clip otherwise. Everything is validated
    // before anything is placed (atomic). The bin lookup is the caller's
    // (MediaTools); this does the track / lock / overlap checks and calls
    // TimelinePanel.placeBinClip() (the same function the drop uses).
    struct AddClipSpec {
        QString binItemId;
        QString itemName;
        QString itemPath;           // as stored in the bin (file:// URL)
        bool isTitle = false;
        QString timelineRef;        // another timeline as a clip: its id (binItemId is empty then)
        double nestedLength = 0;    // its length, seconds
        QString titleParams;        // titles: the bin item's params JSON
        bool hasVideo = true;
        bool hasAudio = false;
        // Which parts of the media to place (MediaTools resolves the video /
        // audio arguments; defaults = what the media has). Video media with
        // placeVideo false: ONLY its audio, as an audio-only clip on the
        // audio track (trackId if it is one, else audioTrackId, else the
        // matching A track). placeAudio false: the video clip only.
        bool placeVideo = true;
        bool placeAudio = true;
        QString trackId;            // main track
        QString audioTrackId;       // "" = the matching track of trackId (V1 -> A1)
        qint64 startFrame = 0;
        qint64 durationFrames = 1;
        qint64 inPointFrame = 0;
        double fps = 30;
        // Effects written onto the new clips in the SAME undo step. At most
        // one of the two (effectsGiven = the `effects` argument was present,
        // even if empty). effects: [{type, name?, enabled?, params?,
        // mediaType?}]; ids are always generated (fresh). Video effects go
        // to the video / title clip, audio effects to the audio clip when
        // one is created (others are skipped with a warning).
        bool effectsGiven = false;
        QJsonArray effects;
        QString copyEffectsFromClipId;   // copy this clip's stack, fresh ids
    };
    // Errors: not_found (track / clip to copy effects from), invalid_argument
    // (track type, effects), track_locked, overlap (details: clipIds,
    // conflicts, freeGap, nextFitStart), no_project / busy. Result adds
    // videoClipId / audioClipId / audioTrackId (null when no audio part) and
    // effects: [{clipId, effectId, type, isDefaultFit}].
    QJsonObject addClip(const AddClipSpec &spec, const EditContext &ctx = {});
    // Several items as ONE undo step ("Add clips"), ATOMIC: every item is
    // validated first - also against the items before it in the batch - and
    // an error names the failing item (details.itemIndex). One engine update
    // for the whole batch. Result: the standard edit fields + items: [{
    // videoClipId, audioClipId|null, audioTrackId|null, effects:[...],
    // warnings}] in input order.
    QJsonObject addClips(const QList<AddClipSpec> &specs, const EditContext &ctx = {});
    // Shared validation of an effects list (what set_clip_effects checks):
    // every entry an object with a type, ids unique, at most one grade entry
    // (ClipEffects.h) whose nodes are corrector/lut3d with unique ids and
    // numeric params (curve-points / lut-file strings). {} when fine.
    static QJsonObject checkEffectList(const QJsonArray &effects);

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
    // Read: {revision, canUndo, canRedo, undo: [{label, ts, source,
    // clientName}] newest LAST, redo: [...] (the next redo LAST)}, each list
    // limited to its `limit` most recent entries; undoTotal/redoTotal.
    QJsonObject undoHistory(int limit) const;

    // --- playhead ---
    // Seeks the timeline to `seconds` (the caller snaps it to the frame
    // grid). Never starts or stops playback; no undo step. Result: {ok,
    // requested_ms, position_ms (the engine's playhead right after the
    // seek, clamped to the timeline), playing}.
    QJsonObject setPlayhead(double seconds);
    // Space key: starts or pauses the timeline's playback; no project change.
    QJsonObject setPlayback(bool play);
    // The engine's playhead in ms (-1 when no engine).
    qint64 playheadMs() const;
    // A seek has not landed yet (the engine's ASYNC_DONE is pending).
    bool seekInFlight() const;

    // --- keyframes (effect parameter animation) ---
    // A keyframe time as the tools pass it: a TIMELINE frame, or seconds
    // from the clip's start (converted + snapped to the timeline grid here).
    struct KeyTime {
        bool isOffset = false;
        qint64 frame = 0;        // timeline frame (isOffset false)
        double offsetSec = 0;    // from the clip start (isOffset true)
    };
    struct KeyPoint {
        KeyTime time;
        double value = 0;
        bool hold = false;       // grade only: the value stays until the next keyframe
    };
    // Stored form (ClipEffects.cpp): params[param] = {"kf":[{"t": clip MEDIA
    // time (sourceOffset-based) s, "v": value}]}, linear interpolation,
    // held flat before the first / after the last point.
    // effectId "grade" = the clip's grade (Colour tab): param is
    // "<node id>/<param>" (GradeKeys.h) and a point may have "hold".
    QJsonObject listKeyframes(const QString &clipId, const QString &effectId, const QString &param,
                              double fps) const;
    // Adds / updates (same frame) points; replace = the given points become
    // the whole curve. A static param becomes animated. One undo step
    // through TimelinePanel.setClipEffectParams() (the keyframe editor's
    // path).
    QJsonObject setKeyframes(const QString &clipId, const QString &effectId, const QString &param,
                             const QList<KeyPoint> &points, bool replace, double fps,
                             const EditContext &ctx = {});
    // Removes the points at `times` (each must exist, matched to the frame)
    // or all of them; an empty curve turns the param static again with
    // staticValue (default: the first keyframe's value).
    QJsonObject removeKeyframes(const QString &clipId, const QString &effectId, const QString &param,
                                const QList<KeyTime> &times, bool all, std::optional<double> staticValue,
                                double fps, const EditContext &ctx = {});

    // EffectParamInfo for QML (EffectInspectorPanel).
    Q_INVOKABLE QVariantMap effectParamRanges() const;
    Q_INVOKABLE QVariantMap nonAnimatableParams() const;

    static QJsonObject error(const QString &code, const QString &message,
                             const QJsonObject &details = {});
    // no_project / busy error, or {} when edits are allowed (what every
    // edit method checks first); for tools implemented outside this class.
    QJsonObject readyError() const { return guard(); }

    // --- read access for the MCP read tools (src/core/ai/TimelineQueries) ---
    // The model as serializeTimelineState() returns it: {tracks: [...],
    // clips: [...]} (empty when no timeline). Never changes anything.
    QJsonObject timelineState() const;
    QObject *timelinePanel() const { return m_panel.data(); }
    QObject *timelineEngine() const;
    // An in-scene modal Popup/Dialog (Qt Quick Controls) is open in the
    // timeline's window: its objectName or class, "" when none.
    QString openModalPopup() const;
    QObject *workspace() const { return m_workspace.data(); }
    // EffectBrowserPanel.qml's preset catalog (its `categories`), handed
    // over once at creation (list_effect_types).
    Q_INVOKABLE void setEffectCatalog(const QVariant &categories);
    QJsonArray effectCatalog() const { return m_effectCatalog; }

    // --- multiple timelines (TimelineStore, QML) ---
    // The store QObject (workspace.timelineStore), nullptr when unavailable.
    QObject *timelineStore() const;
    // list_timelines: {ok:true, timelines:[{id,name,active,clipCount,settings}]}.
    QJsonObject listTimelines() const;
    // switch/create/rename/delete: {ok:true, ...} or {ok:false, error:{code,message}}.
    QJsonObject switchTimeline(const QString &timelineId);
    // options: profile (auto | width + height, fps), fit, videoTracks / audioTracks
    // (empty timeline only), notes, rescale (duplicate with another size).
    QJsonObject createTimeline(const QString &name, const QString &duplicateOf,
                               const QJsonObject &options = QJsonObject());
    // set_timeline_settings: profile / fit / notes of any timeline (args as the tool's).
    QJsonObject setTimelineSettings(const QString &timelineId, const QJsonObject &args, const EditContext &ctx);
    QJsonObject renameTimeline(const QString &timelineId, const QString &name);
    QJsonObject deleteTimeline(const QString &timelineId);
    // {ok, clip: {itemName, durationSeconds, hasVideo, hasAudio, ...}}: this timeline as a clip of the active one.
    QJsonObject nestedPlacement(const QString &timelineId) const;

signals:
    void attachedChanged();
    // After every call that changed the timeline (for the live view / AI log).
    void edited(const QJsonObject &result, const QString &source, const QString &clientName);

private:
    struct Snapshot {
        QString raw;
        QJsonArray tracks;
        QJsonArray clips;
        QJsonArray grade;            // the grade of the whole timeline: [entry] or []
        int trackRow(const QString &trackId) const;
        QJsonObject track(const QString &trackId) const;
        QJsonObject clip(const QString &clipId) const;
        // What the grade tools work on: a clip, or for "@timeline" the grade of
        // the whole timeline as if it was a clip from its start to its end.
        QJsonObject graded(const QString &clipId) const;
    };

    bool invoke(const char *fn, QVariant *ret, const QVariantList &args) const;
    Snapshot snapshot() const;
    // no_project / busy error, or an empty object when edits are allowed.
    QJsonObject transitionResult(QJsonObject res, const Snapshot &before, const QString &clipId);
    static QJsonObject lockedError(const Snapshot &s, const QStringList &clipIds);
    QJsonObject guard() const;
    // Runs fn(args) with ctx's attribution and builds the result from the
    // model diff. `ret` receives fn's return value.
    QJsonObject run(const char *fn, const QVariantList &args, const EditContext &ctx,
                    const Snapshot &before, QVariant *ret = nullptr);
    QJsonObject historyStep(bool isUndo, const QString &expectLabel, const EditContext &ctx);
    struct Occupied {
        QString clipId, trackId;
        qint64 start = 0, end = 0;   // frames, [start, end)
        int item = -1;               // batch item that will occupy it (-1 = an existing clip)
    };
    struct PlannedClip {
        QVariantMap options;         // TimelinePanel.placeBinClip's argument
        QString mainType, audioTrack;
        QString mainTrack;            // the track of the main (video / audio-only) clip
        QJsonArray warnings;
    };
    // Validates one add_clip item against the snapshot, the existing clips
    // and the earlier items of the batch (`batch`); on success appends its
    // occupancy to *batch and fills *out. itemIndex < 0: single add_clip.
    QJsonObject planAddClip(const AddClipSpec &spec, const Snapshot &before, const QList<Occupied> &existing,
                            QList<Occupied> *batch, int itemIndex, PlannedClip *out) const;
    static QList<Occupied> occupancyOf(const QJsonArray &clips, double fps);
    // "video" / "audio" of an effect type from the catalog, "" when unknown.
    QString effectMediaType(const QString &type) const;
    QJsonObject planEffects(const AddClipSpec &spec, const Snapshot &before, bool hasVideoClip, bool hasAudioClip,
                            QVariantList *videoFx, QVariantList *audioFx, QJsonArray *warnings) const;
    // Shared validation of the keyframe tools: clip, effect, animatable
    // param. Fills *clip / *effect, or returns the error.
    QJsonObject keyframeTarget(const Snapshot &s, const QString &clipId, const QString &effectId,
                               const QString &param, QJsonObject *clip, QJsonObject *effect) const;
    QJsonObject writeParamValue(const QString &clipId, const QString &effectId, const QString &param,
                                const QJsonValue &value, const QString &label, const EditContext &ctx,
                                const Snapshot &before);
    static QVariant plain(const QVariant &v);   // QJSValue -> plain QVariant

    QPointer<QObject> m_panel;
    QPointer<QObject> m_workspace;
    QJsonArray m_effectCatalog;
};

#endif // EDITCOMMANDS_H
