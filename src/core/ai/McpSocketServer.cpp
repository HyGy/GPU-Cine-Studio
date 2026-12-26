#include "McpSocketServer.h"
#include "McpSession.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLoggingCategory>

#include <algorithm>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

Q_LOGGING_CATEGORY(lcMcpServer, "gcs.mcp")

static QString disconnectedText()
{
    return QStringLiteral("The user disconnected this client in Settings > AI. It stays disconnected from this window until the "
                          "client is started again. Do not try to connect again unless the user asks.");
}

// The program behind a connection: a `gpu-cine-studio --mcp` relay stands for the one that started it.
static qint64 programOf(qint64 pid)
{
    QFile cmd(QStringLiteral("/proc/%1/cmdline").arg(pid));
    if (!cmd.open(QIODevice::ReadOnly) || !cmd.readAll().split('\0').contains("--mcp")) return pid;
    QFile st(QStringLiteral("/proc/%1/status").arg(pid));
    if (!st.open(QIODevice::ReadOnly)) return pid;
    for (const QByteArray &line : st.readAll().split('\n')) {
        if (!line.startsWith("PPid:")) continue;
        const qint64 parent = line.mid(5).trimmed().toLongLong();
        return parent > 1 ? parent : pid;
    }
    return pid;
}

McpSocketServer::McpSocketServer(ToolBackend *backend, QObject *parent)
    : QObject(parent), m_backend(backend)
{
}

McpSocketServer::~McpSocketServer()
{
    stop();
}

bool McpSocketServer::isListening() const
{
    return m_server && m_server->isListening();
}

bool McpSocketServer::start(const QString &path, QString *error)
{
    stop();
    if (!Mcp::socketPathFits(path)) {
        if (error) *error = QStringLiteral("socket path too long (%1 bytes, limit %2): %3")
                                .arg(QFile::encodeName(path).size()).arg(Mcp::kSunPathMax - 1).arg(path);
        return false;
    }
    // Our own pid's path only: a leftover from a crashed earlier process
    // that had the same pid.
    QLocalServer::removeServer(path);
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    m_server->setMaxPendingConnections(Mcp::kMaxSessions + 2);
    if (!m_server->listen(path)) {
        if (error) *error = QStringLiteral("cannot listen on %1: %2").arg(path, m_server->errorString());
        delete m_server;
        m_server = nullptr;
        return false;
    }
    const QByteArray p = QFile::encodeName(path);
    ::chmod(p.constData(), 0600);
    if (Mcp::fileMode(path) != 0600) {
        if (error) *error = QStringLiteral("cannot set mode 0600 on %1").arg(path);
        m_server->close();
        delete m_server;
        m_server = nullptr;
        QFile::remove(path);
        return false;
    }
    m_path = path;
    connect(m_server, &QLocalServer::newConnection, this, &McpSocketServer::onNewConnection);
    return true;
}

void McpSocketServer::stop()
{
    const bool had = !m_sessions.isEmpty();
    const auto socks = m_sessions.keys();
    for (QLocalSocket *s : socks) dropSession(s);
    if (m_server) {
        m_server->close();
        delete m_server;
        m_server = nullptr;
        if (!m_path.isEmpty()) QFile::remove(m_path);
    }
    m_path.clear();
    if (had) emit clientsChanged();
}

void McpSocketServer::onNewConnection()
{
    while (QLocalSocket *sock = m_server->nextPendingConnection()) {
        // Peer credentials: the socket file is 0600 in a 0700 dir already;
        // this catches anything that got past that (e.g. root-owned helpers).
        struct ucred cred {};
        socklen_t len = sizeof(cred);
        const int fd = int(sock->socketDescriptor());
        if (fd < 0 || ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 || cred.uid != ::getuid()) {
            qCWarning(lcMcpServer) << "MCP: refused connection from uid" << cred.uid << "pid" << cred.pid;
            sock->abort();
            sock->deleteLater();
            continue;
        }
        if (m_sessions.size() >= Mcp::kMaxSessions) {
            qCWarning(lcMcpServer) << "MCP: refused connection from pid" << cred.pid << "- already"
                                   << Mcp::kMaxSessions << "AI clients";
            sock->write(Mcp::encode(Mcp::errorResponse(
                QJsonValue::Null, -32000, QStringLiteral("too many AI clients (%1)").arg(Mcp::kMaxSessions))));
            connect(sock, &QLocalSocket::disconnected, sock, &QObject::deleteLater);
            sock->flush();
            sock->disconnectFromServer();
            continue;
        }
        auto *c = new Conn;
        c->seq = m_nextSeq++;
        c->since = QDateTime::currentMSecsSinceEpoch();
        c->pid = programOf(cred.pid);
        c->folder = QFileInfo(QStringLiteral("/proc/%1/cwd").arg(c->pid)).symLinkTarget();
        c->session = new McpSession(m_backend, QStringLiteral("s%1").arg(c->seq), this);
        m_sessions.insert(sock, c);
        connect(c->session, &McpSession::send, sock, [this, sock](const QJsonObject &msg) {
            if (sock->state() != QLocalSocket::ConnectedState) return;
            sock->write(Mcp::encode(msg));
            if (sock->bytesToWrite() > Mcp::kMaxOutboundPending) {
                qCWarning(lcMcpServer) << "MCP: client does not read its responses, dropping the session";
                QMetaObject::invokeMethod(this, [this, sock] { dropSession(sock); }, Qt::QueuedConnection);
            }
        });
        McpSession *session = c->session;
        connect(session, &McpSession::initialized, this, [this, session](const QString &) {
            emit sessionInitialized(session);
            emit clientsChanged();
        });
        connect(session, &McpSession::closeRequested, this, [this, sock] {
            QMetaObject::invokeMethod(this, [this, sock] {
                if (m_sessions.contains(sock)) {
                    closeSession(sock);
                    emit clientsChanged();
                }
            }, Qt::QueuedConnection);
        });
        connect(c->session, &McpSession::toolCalled, this, &McpSocketServer::toolCalled);
        connect(c->session, &McpSession::toolCalled, this, [this, sock](const QString &, const QString &tool) {
            if (Conn *k = m_sessions.value(sock)) {
                k->lastTool = tool;
                k->lastAt = QDateTime::currentMSecsSinceEpoch();
            }
        });
        connect(sock, &QLocalSocket::readyRead, this, [this, sock] { onReadyRead(sock); });
        connect(sock, &QLocalSocket::disconnected, this, [this, sock] {
            if (m_sessions.contains(sock)) {
                dropSession(sock);
                emit clientsChanged();
            }
        });
        qCInfo(lcMcpServer) << "MCP: client connected (pid" << cred.pid << ")";
        emit clientsChanged();
        if (sock->bytesAvailable() > 0) onReadyRead(sock);
    }
}

void McpSocketServer::onReadyRead(QLocalSocket *sock)
{
    Conn *c = m_sessions.value(sock);
    if (!c) return;
    c->reader.append(sock->readAll());
    QByteArray line;
    while (c->reader.next(&line)) {
        c->session->handleLine(line);
        // handleLine may have dropped the session (outbound overflow is
        // queued, so c is still valid here).
        if (!m_sessions.contains(sock)) return;
    }
    if (c->reader.overflow()) {
        qCWarning(lcMcpServer) << "MCP: request line longer than" << Mcp::kMaxInboundLine << "bytes, dropping the session";
        dropSession(sock);
        emit clientsChanged();
    }
}

void McpSocketServer::dropSession(QLocalSocket *sock)
{
    Conn *c = m_sessions.take(sock);
    if (!c) return;
    sock->disconnect(this);
    if (c->session) {
        c->session->disconnect(sock);
        delete c->session;
    }
    delete c;
    if (sock->state() != QLocalSocket::UnconnectedState) {
        sock->flush();
        sock->abort();
    }
    sock->deleteLater();
}

void McpSocketServer::closeSession(QLocalSocket *sock)
{
    Conn *c = m_sessions.take(sock);
    if (!c) return;
    sock->disconnect(this);
    if (c->session) {
        c->session->disconnect(sock);
        delete c->session;
    }
    delete c;
    if (sock->state() == QLocalSocket::UnconnectedState) {
        sock->deleteLater();
        return;
    }
    connect(sock, &QLocalSocket::disconnected, sock, &QObject::deleteLater);
    sock->disconnectFromServer();   // flushes pending output first
}

QStringList McpSocketServer::clientNames() const
{
    QList<Conn *> conns = m_sessions.values();
    std::sort(conns.begin(), conns.end(), [](Conn *a, Conn *b) { return a->seq < b->seq; });
    QStringList out;
    for (Conn *c : conns)
        if (c->session->isApproved()) out << c->session->clientName();
    return out;
}

void McpSocketServer::disconnectAll()
{
    const auto conns = m_sessions.values();
    for (Conn *c : conns) c->session->deny(disconnectedText());
}

QVariantList McpSocketServer::connections() const
{
    QList<Conn *> conns = m_sessions.values();
    std::sort(conns.begin(), conns.end(), [](Conn *a, Conn *b) { return a->seq < b->seq; });
    QVariantList out;
    for (Conn *c : conns) {
        if (!c->session->isApproved()) continue;
        out << QVariantMap{{QStringLiteral("id"), c->session->sessionId()}, {QStringLiteral("name"), c->session->clientName()},
                           {QStringLiteral("since"), c->since}, {QStringLiteral("lastAt"), c->lastAt}, {QStringLiteral("lastTool"), c->lastTool},
                           {QStringLiteral("pid"), c->pid}, {QStringLiteral("folder"), c->folder},
                           {QStringLiteral("purpose"), c->session->purpose()}};
    }
    return out;
}

McpSession *McpSocketServer::session(const QString &id) const
{
    for (Conn *c : m_sessions)
        if (c->session->sessionId() == id) return c->session;
    return nullptr;
}

void McpSocketServer::disconnectClient(const QString &id)
{
    const auto conns = m_sessions.values();
    for (Conn *c : conns)
        if (c->session->sessionId() == id) c->session->deny(disconnectedText());
}

void McpSocketServer::notifyToolsChanged()
{
    for (Conn *c : std::as_const(m_sessions)) c->session->notifyToolsChanged();
}
