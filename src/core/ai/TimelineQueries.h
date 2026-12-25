#ifndef TIMELINEQUERIES_H
#define TIMELINEQUERIES_H

#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QString>

class BackendManager;
class EditCommands;
class QQmlEngine;
class ToolRegistry;

// MCP read tools over the timeline, the project and the project bin (MCP
// phase 2 slice 3): get_project, get_timeline (compact whole timeline,
// helpers in TimelineCompact.h), list_tracks, list_clips, get_clip,
// list_transitions, list_bin_items, get_bin_item, list_effect_types.
// Schemas: src/core/ai/schemas/<tool>.json (qrc :/ai/schemas/), the single
// source of truth for arguments (ToolRegistry validates them) and results.
//
// Read-only by construction: the timeline comes from
// TimelinePanel.serializeTimelineState() (EditCommands::timelineState()),
// the bin from ProjectBinModel's roles, proxy state from CacheManager's
// in-memory table, "missing" from the last media check / the engine's
// clipMediaMissing flag (clipsModel role) - no filesystem access, no
// setter, no engine call that could start a rebuild. GUI thread only.
class TimelineQueries {
public:
    TimelineQueries(EditCommands *edit, QQmlEngine *engine, QObject *root);

    // Loads the schema files and registers the nine tools.
    void registerTools(ToolRegistry *registry);

    // Shared with get_status (AiControl).
    static QObject *timelineEngine(QObject *root);
    // project/fps as a number (FrameRate::parse); 30 when "auto"/unparsable,
    // like TimelinePanel.projectFps(). num/den optional out.
    static double projectFps(int *num = nullptr, int *den = nullptr);
    // Loads :/ai/schemas/<name>.json ({} + a warning when missing).
    static QJsonObject loadSpec(const QString &name);

    QJsonObject getProject(const QJsonObject &args) const;
    QJsonObject getTimeline(const QJsonObject &args) const;
    QJsonObject listTimelines(const QJsonObject &args) const;
    QJsonObject listTracks(const QJsonObject &args) const;
    QJsonObject listClips(const QJsonObject &args) const;
    QJsonObject getClip(const QJsonObject &args) const;
    QJsonObject listTransitions(const QJsonObject &args) const;
    QJsonObject listBinItems(const QJsonObject &args) const;
    QJsonObject getBinItem(const QJsonObject &args) const;
    QJsonObject listEffectTypes(const QJsonObject &args) const;

    struct Model;   // one snapshot of the timeline + derived indexes (.cpp)

    // no_project / busy error, else {}: what every read checks first.
    QJsonObject guard() const;

private:
    Model model() const;
    BackendManager *backend() const;

    QPointer<EditCommands> m_edit;
    QPointer<QQmlEngine> m_engine;
    QPointer<QObject> m_root;
};

#endif // TIMELINEQUERIES_H
