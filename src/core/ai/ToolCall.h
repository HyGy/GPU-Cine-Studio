#ifndef TOOLCALL_H
#define TOOLCALL_H

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <atomic>
#include <functional>
#include <memory>

// Who a tool call is made for (MCP plan 2.1/2.6). Converted to EditContext
// for edits: source "ai" makes the undo label "AI: ...".
struct CallContext {
    QString source = QStringLiteral("user");   // "user" | "ai"
    QString clientName;
    QString sessionId;
    // The user has not allowed this client yet (connection approval): only
    // tools that are safe before approval are called, with minimal output.
    bool approvalPending = false;
    // Long running tools: set by the registry when the caller gave up (the
    // tool answers soon with error "cancelled"), and a way to say how far it is
    // (0..1; null when the caller did not ask). GUI thread.
    std::shared_ptr<std::atomic<bool>> cancelled;
    std::function<void(double progress, const QString &message)> progress;
};

// What a tool front-end (McpSession today, the in-app assistant in phase
// 3b) needs from the tool side. Knows nothing about MCP framing or sockets.
//
// Tool results use the EditCommands convention: {ok:true, ...} or
// {ok:false, error:{code, message[, details]}}. `done` may be called
// synchronously from inside callTool() or later; exactly once.
class ToolBackend {
public:
    virtual ~ToolBackend() = default;

    // [{name, title?, description, inputSchema, outputSchema?, annotations}]
    // in the newest protocol form; read-only mode hides the edit tools.
    virtual QJsonArray toolList(bool readOnlyMode) const = 0;
    virtual bool hasTool(const QString &name) const = 0;
    virtual bool isReadOnlyTool(const QString &name) const = 0;
    virtual bool readOnlyMode() const = 0;
    virtual void callTool(quint64 callId, const QString &name, const QJsonObject &args,
                          const CallContext &ctx,
                          std::function<void(const QJsonObject &result, const QJsonArray &extraContent)> done) = 0;
    // Best effort: a queued call is dropped, a long running one is told to stop.
    virtual void cancelCall(quint64 callId) { Q_UNUSED(callId) }
    // {pid, instanceId, projectName, projectPath, windowTitle} - added to
    // every tool result.
    virtual QJsonObject instanceInfo() const = 0;
    virtual QString instructions() const = 0;
    virtual QString serverVersion() const = 0;
};

#endif // TOOLCALL_H
