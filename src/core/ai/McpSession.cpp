#include "McpSession.h"
#include "McpCommon.h"

#include <QJsonArray>
#include <QJsonDocument>

quint64 McpSession::s_nextCallId = 1;

McpSession::McpSession(ToolBackend *backend, const QString &sessionId, QObject *parent)
    : QObject(parent), m_backend(backend), m_sessionId(sessionId)
{
}

McpSession::~McpSession()
{
    // Calls still running in the backend: their done() is guarded by a
    // QPointer to this session and becomes a no-op.
    if (m_backend) {
        for (const Pending &p : std::as_const(m_pending)) m_backend->cancelCall(p.callId);
    }
}

void McpSession::reply(const QJsonValue &id, const QJsonObject &result)
{
    emit send(Mcp::response(id, result));
}

void McpSession::replyError(const QJsonValue &id, int code, const QString &message)
{
    emit send(Mcp::errorResponse(id, code, message));
}

void McpSession::handleLine(const QByteArray &line)
{
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError) {
        replyError(QJsonValue::Null, -32700, QStringLiteral("parse error: %1").arg(err.errorString()));
        return;
    }
    if (doc.isArray()) {
        replyError(QJsonValue::Null, -32600, QStringLiteral("batching not supported"));
        return;
    }
    if (!doc.isObject()) {
        replyError(QJsonValue::Null, -32600, QStringLiteral("invalid request: not a JSON object"));
        return;
    }
    handleMessage(doc.object());
}

void McpSession::handleMessage(const QJsonObject &msg)
{
    const bool hasId = msg.contains(QStringLiteral("id"));
    const QJsonValue id = msg.value(QStringLiteral("id"));
    const QJsonValue methodV = msg.value(QStringLiteral("method"));

    if (!methodV.isString()) {
        // A response from the client (we never send requests) - ignore;
        // anything else is malformed.
        if (hasId && (msg.contains(QStringLiteral("result")) || msg.contains(QStringLiteral("error"))))
            return;
        replyError(hasId && (id.isString() || id.isDouble()) ? id : QJsonValue(QJsonValue::Null), -32600,
                   QStringLiteral("invalid request: method missing"));
        return;
    }
    const QString method = methodV.toString();
    const QJsonValue paramsV = msg.value(QStringLiteral("params"));
    if (!paramsV.isUndefined() && !paramsV.isNull() && !paramsV.isObject()) {
        if (hasId) replyError(id.isString() || id.isDouble() ? id : QJsonValue(QJsonValue::Null), -32602,
                              QStringLiteral("params must be an object"));
        return;
    }
    const QJsonObject params = paramsV.toObject();

    if (!hasId) {
        handleNotification(method, params);
        return;
    }
    if (!id.isString() && !id.isDouble()) {
        replyError(QJsonValue::Null, -32600, QStringLiteral("invalid request: id must be a string or number"));
        return;
    }
    handleRequest(id, method, params);
}

void McpSession::handleNotification(const QString &method, const QJsonObject &params)
{
    if (method == QLatin1String("notifications/cancelled")) {
        const QString key = Mcp::idKey(params.value(QStringLiteral("requestId")));
        auto it = m_pending.find(key);
        if (it == m_pending.end()) return;
        it->cancelled = true;
        if (m_backend) m_backend->cancelCall(it->callId);
        return;
    }
    // notifications/initialized and anything else: nothing to do.
}

void McpSession::handleRequest(const QJsonValue &id, const QString &method, const QJsonObject &params)
{
    if (method == QLatin1String("ping")) {
        reply(id, {});
        return;
    }
    if (method == QLatin1String("initialize")) {
        if (m_initialized) {
            replyError(id, -32600, QStringLiteral("already initialized"));
            return;
        }
        m_version = Mcp::negotiateVersion(params.value(QStringLiteral("protocolVersion")).toString());
        m_clientName = Mcp::sanitizeClientName(
            params.value(QStringLiteral("clientInfo")).toObject().value(QStringLiteral("name")).toString());
        m_initialized = true;
        QJsonObject serverInfo{{QStringLiteral("name"), QStringLiteral("gpu-cine-studio")},
                               {QStringLiteral("version"), m_backend ? m_backend->serverVersion() : QString()}};
        if (Mcp::hasStructuredContent(m_version))
            serverInfo.insert(QStringLiteral("title"), QStringLiteral("GPU Cine Studio"));
        reply(id, QJsonObject{
            {QStringLiteral("protocolVersion"), m_version},
            {QStringLiteral("capabilities"),
             QJsonObject{{QStringLiteral("tools"), QJsonObject{{QStringLiteral("listChanged"), true}}}}},
            {QStringLiteral("serverInfo"), serverInfo},
            {QStringLiteral("instructions"), m_backend ? m_backend->instructions() : QString()},
        });
        emit initialized(m_clientName);
        return;
    }
    if (!m_initialized) {
        replyError(id, -32002, QStringLiteral("server not initialized: send initialize first"));
        return;
    }
    if (m_denied) {
        replyError(id, -32000, QStringLiteral("connection denied by the user"));
        return;
    }
    if (method == QLatin1String("tools/list")) {
        QJsonArray tools = m_backend ? m_backend->toolList(m_backend->readOnlyMode()) : QJsonArray();
        if (m_approvalPending) {
            QJsonArray allowed;
            for (const QJsonValue &t : tools)
                if (allowedWhilePending(t.toObject().value(QStringLiteral("name")).toString())) allowed.append(t);
            tools = allowed;
        }
        reply(id, QJsonObject{{QStringLiteral("tools"), Mcp::shapeToolList(tools, m_version)}});
        return;
    }
    if (method == QLatin1String("tools/call")) {
        callTool(id, params);
        return;
    }
    replyError(id, -32601, QStringLiteral("method not found: %1").arg(method));
}

void McpSession::callTool(const QJsonValue &id, const QJsonObject &params)
{
    const QString key = Mcp::idKey(id);
    if (m_pending.contains(key)) {
        replyError(id, -32600, QStringLiteral("duplicate request id"));
        return;
    }
    const QJsonValue nameV = params.value(QStringLiteral("name"));
    if (!nameV.isString() || nameV.toString().isEmpty()) {
        replyError(id, -32602, QStringLiteral("tools/call: name (string) is required"));
        return;
    }
    const QString name = nameV.toString();
    if (!m_backend || !m_backend->hasTool(name)) {
        replyError(id, -32602, QStringLiteral("unknown tool: %1").arg(name));
        return;
    }
    QJsonObject instance = m_backend->instanceInfo();
    if (m_approvalPending)   // nothing about the project before the user allowed it
        instance = QJsonObject{{QStringLiteral("pid"), instance.value(QStringLiteral("pid"))}};
    if (m_approvalPending && !allowedWhilePending(name)) {
        reply(id, Mcp::toolResult(Mcp::toolError(
                      QStringLiteral("approval_pending"),
                      QStringLiteral("The user has not allowed this AI client to connect to this GPU Cine Studio "
                                     "window yet. Ask the user to click Allow in the app window, then retry "
                                     "(tools/list_changed is sent when allowed)."),
                      {}, instance),
                  true, m_version));
        emit toolCalled(m_clientName, name, false, QStringLiteral("approval_pending"), 0);
        return;
    }
    const QJsonValue argsV = params.value(QStringLiteral("arguments"));
    if (!argsV.isUndefined() && !argsV.isNull() && !argsV.isObject()) {
        reply(id, Mcp::toolResult(Mcp::toolError(QStringLiteral("invalid_argument"),
                                                 QStringLiteral("arguments must be an object"), {}, instance),
                                  true, m_version));
        emit toolCalled(m_clientName, name, false, QStringLiteral("invalid_argument"), 0);
        return;
    }
    if (m_backend->readOnlyMode() && !m_backend->isReadOnlyTool(name)) {
        reply(id, Mcp::toolResult(Mcp::toolError(QStringLiteral("denied"),
                                                 QStringLiteral("This window allows read-only AI access; %1 changes the project.")
                                                     .arg(name),
                                                 {}, instance),
                                  true, m_version));
        emit toolCalled(m_clientName, name, false, QStringLiteral("denied"), 0);
        return;
    }

    Pending p;
    p.id = id;
    p.callId = s_nextCallId++;
    p.tool = name;
    p.timer.start();
    const quint64 callId = p.callId;
    m_pending.insert(key, p);

    CallContext ctx;
    ctx.source = QStringLiteral("ai");
    ctx.clientName = m_clientName;
    ctx.sessionId = m_sessionId;
    ctx.approvalPending = m_approvalPending;

    QPointer<McpSession> self(this);
    // notifications/progress for a client that asked for it (_meta.progressToken).
    const QJsonValue token = params.value(QStringLiteral("_meta")).toObject().value(QStringLiteral("progressToken"));
    if (token.isString() || token.isDouble())
        ctx.progress = [self, key, callId, token](double progress, const QString &message) {
            if (!self) return;
            const auto it = self->m_pending.constFind(key);
            if (it == self->m_pending.constEnd() || it->callId != callId || it->cancelled) return;
            emit self->send(Mcp::notification(QStringLiteral("notifications/progress"),
                                              QJsonObject{{QStringLiteral("progressToken"), token},
                                                          {QStringLiteral("progress"), progress},
                                                          {QStringLiteral("total"), 1},
                                                          {QStringLiteral("message"), message}}));
        };
    m_backend->callTool(callId, name, argsV.toObject(), ctx,
                        [self, key, callId](const QJsonObject &result, const QJsonArray &extra) {
        if (!self) return;
        auto it = self->m_pending.find(key);
        if (it == self->m_pending.end() || it->callId != callId) return;
        const Pending done = *it;
        self->m_pending.erase(it);
        const bool ok = result.value(QStringLiteral("ok")).toBool();
        const QString code = ok ? QString()
                                : result.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString();
        emit self->toolCalled(self->m_clientName, done.tool, ok, code, done.timer.elapsed());
        if (done.cancelled) return;   // notifications/cancelled: no response
        QJsonObject instance = self->m_backend ? self->m_backend->instanceInfo() : QJsonObject();
        if (self->m_approvalPending)
            instance = QJsonObject{{QStringLiteral("pid"), instance.value(QStringLiteral("pid"))}};
        if (ok) {
            QJsonObject structured = result;
            structured.insert(QStringLiteral("instance"), instance);
            self->reply(done.id, Mcp::toolResult(structured, false, self->m_version, extra));
        } else {
            QJsonObject err{{QStringLiteral("error"), result.value(QStringLiteral("error"))},
                            {QStringLiteral("instance"), instance}};
            self->reply(done.id, Mcp::toolResult(err, true, self->m_version));
        }
    });
}

void McpSession::notifyToolsChanged()
{
    if (m_initialized && !m_denied) emit send(Mcp::notification(QStringLiteral("notifications/tools/list_changed")));
}

bool McpSession::allowedWhilePending(const QString &tool)
{
    return tool == QLatin1String("get_status") || tool == QLatin1String("introduce");
}

void McpSession::setApprovalPending()
{
    m_approvalPending = true;
}

void McpSession::approve()
{
    if (!m_approvalPending || m_denied) return;
    m_approvalPending = false;
    notifyToolsChanged();
}

void McpSession::deny(const QString &message)
{
    if (m_denied) return;
    m_denied = true;
    emit send(Mcp::errorResponse(QJsonValue::Null, -32000, message,
                                 QJsonObject{{QStringLiteral("code"), QStringLiteral("connection_denied")}}));
    emit closeRequested();
}
