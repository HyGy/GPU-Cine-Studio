#ifndef TOOLREGISTRY_H
#define TOOLREGISTRY_H

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>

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
//
// MCP phase 2 slice 1: read tools registered from outside (get_status,
// AiControl) and MCP annotations (readOnlyHint, destructiveHint,
// idempotentHint, openWorldHint) in list(). Full JSON schemas and the async
// call path come with slice 2 (ToolRegistry v2).
class ToolRegistry {
public:
    explicit ToolRegistry(EditCommands *edit);

    QJsonObject call(const QString &name, const QJsonObject &args, const EditContext &ctx);
    // [{name, title?, description, inputSchema, annotations}] - minimal input
    // schemas for the edit tools for now. readOnlyMode hides the edit tools.
    QJsonArray list(bool readOnlyMode = false) const;
    bool has(const QString &name) const;
    bool isReadOnly(const QString &name) const;

    // A read-only tool implemented elsewhere. spec: {name, title?,
    // description, inputSchema, annotations?}; readOnlyHint is forced true.
    // handler returns an EditCommands-style result ({ok:true,...} /
    // {ok:false,error}).
    using ReadHandler = std::function<QJsonObject(const QJsonObject &args)>;
    void registerReadTool(const QJsonObject &spec, ReadHandler handler);

private:
    struct ReadTool {
        QJsonObject spec;
        ReadHandler handler;
    };
    EditCommands *m_edit;
    QList<ReadTool> m_readTools;
};

#endif // TOOLREGISTRY_H
