#ifndef MCPSESSION_H
#define MCPSESSION_H

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>

#include "ToolCall.h"

// One MCP client session, protocol only (MCP plan 2.1/2.4): no I/O. The
// transport (McpSocketServer) feeds lines in and writes what send() emits.
// Unit-testable with a fake ToolBackend.
//
// - initialize: version negotiation, clientInfo.name; before it only
//   initialize/ping are accepted (-32002).
// - tools/list shaped per negotiated version; tools/call -> ToolBackend,
//   results shaped (structuredContent only >= 2025-06-18, error results
//   never carry it); unknown tool -> -32602; read-only mode -> isError
//   "denied" for edit tools.
// - notifications/cancelled: the call's response is dropped.
// - batches -> -32600, parse errors -> -32700, unknown methods -> -32601.
class McpSession : public QObject {
    Q_OBJECT
public:
    McpSession(ToolBackend *backend, const QString &sessionId, QObject *parent = nullptr);
    ~McpSession() override;

    // One framed line (without '\n').
    void handleLine(const QByteArray &line);
    void handleMessage(const QJsonObject &msg);

    bool isInitialized() const { return m_initialized; }
    QString clientName() const { return m_clientName; }
    QString protocolVersion() const { return m_version; }
    QString sessionId() const { return m_sessionId; }
    int pendingCalls() const { return int(m_pending.size()); }

    // The tool set changed (read-only toggled): notifications/tools/list_changed.
    void notifyToolsChanged();

    // Connection approval (AiControl). While pending, tools/list offers only
    // get_status and every other tools/call is answered with isError
    // "approval_pending"; get_status itself reveals nothing about the
    // project (CallContext::approvalPending). approve() sends list_changed;
    // deny() sends one JSON-RPC error (id null, data.code
    // "connection_denied") and emits closeRequested().
    void setApprovalPending();
    void approve();
    void deny(const QString &message);
    bool isApprovalPending() const { return m_approvalPending; }
    // Initialized and not waiting for approval (listed as a client).
    bool isApproved() const { return m_initialized && !m_approvalPending; }
    static bool allowedWhilePending(const QString &tool);
    // What the client said it is here for (tool "introduce"); "" = nothing yet.
    QString purpose() const { return m_purpose; }
    void setPurpose(const QString &text) { m_purpose = text; }

signals:
    void send(const QJsonObject &msg);
    // After a successful initialize (first connection of this client session).
    void initialized(const QString &clientName);
    // The transport should close this session once its output is written.
    void closeRequested();
    void toolCalled(const QString &clientName, const QString &tool, bool ok,
                    const QString &errorCode, qint64 ms);

private:
    void handleRequest(const QJsonValue &id, const QString &method, const QJsonObject &params);
    void handleNotification(const QString &method, const QJsonObject &params);
    void callTool(const QJsonValue &id, const QJsonObject &params);
    void reply(const QJsonValue &id, const QJsonObject &result);
    void replyError(const QJsonValue &id, int code, const QString &message);

    struct Pending {
        QJsonValue id;
        quint64 callId = 0;
        QString tool;
        QElapsedTimer timer;
        bool cancelled = false;
    };

    ToolBackend *m_backend;
    QString m_sessionId;
    bool m_initialized = false;
    bool m_approvalPending = false;
    bool m_denied = false;
    QString m_clientName = QStringLiteral("MCP client");
    QString m_purpose;
    QString m_version = QStringLiteral("2025-06-18");
    QHash<QString, Pending> m_pending;   // idKey -> call
    static quint64 s_nextCallId;
};

#endif // MCPSESSION_H
