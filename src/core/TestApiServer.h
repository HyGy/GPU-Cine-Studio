#ifndef TESTAPISERVER_H
#define TESTAPISERVER_H

#include <QObject>
#include <QString>
#include <QHash>
#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <memory>

class QQmlApplicationEngine;
class QLocalServer;
class QLocalSocket;
class ToolRegistry;

// Opt-in local automation API, used ONLY to drive the app from an external
// test script instead of simulated mouse/keyboard input (xdotool proved
// unreliable for this app's QML surfaces during development). NEVER
// started unless explicitly requested (see main.cpp) - a creative app
// must not open any listener by default. Unix domain socket only, never
// TCP: unreachable from the network stack, access-controlled by
// filesystem permissions on the socket file itself.
//
// Protocol: newline-delimited JSON, one request per line, one response
// per line, in order, per connection. See cpp for the command list.
class TestApiServer : public QObject {
    Q_OBJECT
public:
    // rootObject: the QML root (ApplicationWindow) - eval/exec run with
    // this as both context object and scope, so every `id` declared in
    // main.qml and every QML singleton resolves naturally.
    // socketPath: empty => default under $XDG_RUNTIME_DIR (or TMPDIR),
    // pid-suffixed so two running instances never collide.
    explicit TestApiServer(QQmlApplicationEngine *engine, QObject *rootObject,
                            const QString &socketPath, QObject *parent = nullptr);
    ~TestApiServer() override;

    // false + qWarning on failure (e.g. stale socket, permission issue) -
    // never fatal, the app continues normally either way.
    bool listen();
    QString socketPath() const { return m_socketPath; }
    // Enables the "tool"/"tools" commands (EditCommands via ToolRegistry).
    void setToolRegistry(ToolRegistry *tools) { m_tools = tools; }

private slots:
    void onNewConnection();
    void onReadyRead();
    void onDisconnected();

private:
    QJsonObject dispatch(const QJsonObject &req);
    QJsonValue evaluate(const QString &expr, QString *errorOut);
    QJsonObject cmdState();
    QJsonObject cmdScreenshot(const QString &path, QString *errorOut);

    QQmlApplicationEngine *m_engine;
    QObject *m_root;
    QLocalServer *m_server;
    QString m_socketPath;
    QHash<QLocalSocket *, QByteArray> m_buffers;
    ToolRegistry *m_tools = nullptr;
    // Responses in request order per connection: a "tool" call may finish
    // later (async tools, the edit queue); later answers wait for it.
    struct Slot {
        QJsonObject response;
        bool ready = false;
    };
    QHash<QLocalSocket *, QList<std::shared_ptr<Slot>>> m_slots;
    void flush(QLocalSocket *sock);
    // "tool" command: answered through the slot when the call finishes.
    void dispatchTool(const QJsonObject &req, std::shared_ptr<Slot> slot, QLocalSocket *sock);

    // "waitFor" / "settle": answered later, when the app itself gets there -
    // a test waits for the event it caused, never for a guessed time.
    struct Waiter {
        QPointer<QLocalSocket> sock;
        std::shared_ptr<Slot> slot;
        QJsonValue id;
        QString expr;                   // waitFor: until true; settle: extra "is quiet" condition
        QDeadlineTimer deadline;
        QElapsedTimer started;
        bool settle = false;
        bool delayed = false;           // settle: running one-shot QML Timers count as busy
        int restMs = 0;                 // settle: this long without a frame / activity
        QElapsedTimer sinceActivity;
        quint64 frames = 0;
        QString busy;                   // settle: what was still going on last
    };
    void startWaiter(const QJsonObject &req, std::shared_ptr<Slot> slot, QLocalSocket *sock);
    void checkWaiters();
    void watchFrames();
    QString pendingTimer() const;
    QList<std::shared_ptr<Waiter>> m_waiters;
    bool m_checking = false;
    quint64 m_frames = 0;               // frames shown by any of the app's windows
    QSet<QObject *> m_watched;
    QTimer m_waitTimer;
};

#endif // TESTAPISERVER_H
