#ifndef MCPSOCKETSERVER_H
#define MCPSOCKETSERVER_H

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include "McpCommon.h"

class QLocalServer;
class QLocalSocket;
class McpSession;
class ToolBackend;

// Transport for the per-instance MCP server (MCP plan 2.2): a QLocalServer
// on <rt>/<pid>.sock, newline framing, SO_PEERCRED uid check, max 4
// sessions, inbound line cap 4 MiB, outbound backlog cap 64 MiB. One
// McpSession per connection. GUI thread only.
class McpSocketServer : public QObject {
    Q_OBJECT
public:
    explicit McpSocketServer(ToolBackend *backend, QObject *parent = nullptr);
    ~McpSocketServer() override;

    // removeServer(path) (our own path only), listen, chmod 0600 + verify.
    bool start(const QString &path, QString *error);
    // Closes every session (clients see the disconnect), the server, and
    // removes the socket file.
    void stop();
    bool isListening() const;
    QString path() const { return m_path; }

    // Names of initialized, approved sessions, connection order.
    QStringList clientNames() const;
    int sessionCount() const { return int(m_sessions.size()); }
    void disconnectAll();
    void notifyToolsChanged();

signals:
    void clientsChanged();
    // A session finished initialize (AiControl decides about approval, synchronously).
    void sessionInitialized(McpSession *session);
    void toolCalled(const QString &clientName, const QString &tool, bool ok,
                    const QString &errorCode, qint64 ms);

private:
    void onNewConnection();
    void onReadyRead(QLocalSocket *sock);
    void dropSession(QLocalSocket *sock);
    // Graceful: lets the queued output (e.g. a denial) reach the peer first.
    void closeSession(QLocalSocket *sock);

    struct Conn {
        McpSession *session = nullptr;
        Mcp::LineReader reader;
        quint64 seq = 0;
    };

    ToolBackend *m_backend;
    QLocalServer *m_server = nullptr;
    QString m_path;
    QHash<QLocalSocket *, Conn *> m_sessions;
    quint64 m_nextSeq = 1;
};

#endif // MCPSOCKETSERVER_H
