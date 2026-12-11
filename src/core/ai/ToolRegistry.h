#ifndef TOOLREGISTRY_H
#define TOOLREGISTRY_H

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include "core/edit/EditCommands.h"

// Maps tool names + JSON arguments onto EditCommands (MCP plan, section C).
// Slice 1: the edit operations that already had a callable TimelinePanel
// function - effects, delete clips, split, trim to playhead, add/delete
// tracks, track properties, undo/redo. Used by TestApiServer's "tool"
// command now and by the MCP server later.
//
// Conventions: seconds (at_s), ids as in the model (clipId, "V1"/"A2",
// effects[].id). Every tool accepts expectedRevision (number): when it does
// not match the current revision the call fails with code "conflict" and
// changes nothing. Results are EditCommands' JSON results.
class ToolRegistry {
public:
    explicit ToolRegistry(EditCommands *edit);

    QJsonObject call(const QString &name, const QJsonObject &args, const EditContext &ctx);
    // [{name, description, inputSchema}] - minimal schemas for now.
    QJsonArray list() const;

private:
    EditCommands *m_edit;
};

#endif // TOOLREGISTRY_H
