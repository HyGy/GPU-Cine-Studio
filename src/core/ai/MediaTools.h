#ifndef MEDIATOOLS_H
#define MEDIATOOLS_H

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>

#include "ToolCall.h"

class BackendManager;
class EditCommands;
class ProjectBinModel;
class QQmlEngine;
class ToolRegistry;

// MCP tools that bring media onto the timeline:
//  - import_media: files / folders (optionally recursive) into the Project
//    Bin. No approval prompt (importing does no harm); instead the call is
//    written to operation_log.txt (Backend.logOperation, AI attributed) and
//    listed in the result. Bin imports are NOT undoable (undoable:false).
//    Every path is validated first; any problem (relative path, missing,
//    unsupported, already in the bin, ...) fails the whole call and imports
//    nothing. Asynchronous: after the import it waits (QTimer + the bin's
//    metadata signals, never a nested event loop) up to waitForMetadata_s
//    for the metadata of the new items.
//  - add_clip: a bin item onto EMPTY timeline space, linked V+A pair like
//    the drag-and-drop, one undo step (EditCommands::addClip ->
//    TimelinePanel.placeBinClip, the code the drop uses).
// Schemas: src/core/ai/schemas/{import_media,add_clip}.json.
class MediaTools : public QObject {
    Q_OBJECT
public:
    MediaTools(EditCommands *edit, QQmlEngine *engine, QObject *root, QObject *parent = nullptr);

    void registerTools(ToolRegistry *registry);

private:
    BackendManager *backend() const;
    ProjectBinModel *bin() const;
    QJsonObject addClip(const QJsonObject &args, const CallContext &ctx);
    void importMedia(const QJsonObject &args, const CallContext &ctx, std::function<void(const QJsonObject &)> done);

    QPointer<EditCommands> m_edit;
    QPointer<QQmlEngine> m_engine;
    QPointer<QObject> m_root;
};

#endif // MEDIATOOLS_H
