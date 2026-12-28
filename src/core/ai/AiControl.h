#ifndef AICONTROL_H
#define AICONTROL_H

#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QWindow>

#include "McpCommon.h"
#include "ToolCall.h"

class QQmlEngine;
class QWindow;
class EditCommands;
class McpSession;
class McpSocketServer;
class TimelineQueries;
class AudioTools;
class BinFrames;
class TranscriptTools;
class StudioTools;
class ProjectTools;
class MediaTools;
class ToolRegistry;

// Per-instance AI control (MCP plan 2.5), QML singleton "AiControl".
// Owns this window's MCP server (McpSocketServer on <rt>/<pid>.sock), its
// discovery file <rt>/<pid>.json and the stale-file cleanup, and is the
// ToolBackend the MCP sessions call (-> ToolRegistry).
//
// Initial serverEnabled: --mcp-server=on|off, else GCS_MCP_SERVER=0|1, else
// the persisted default ai/enableForNewWindows (true). readOnly starts from
// ai/readOnlyForNewWindows (false). serverEnabled/readOnly are live and
// affect only this window; the *ForNewWindows defaults are persisted.
// (Slice 1: no UI yet - Settings > AI and the status pill are slice 7.)
class AiControl : public QObject, public ToolBackend {
    Q_OBJECT
    Q_PROPERTY(bool serverEnabled READ serverEnabled WRITE setServerEnabled NOTIFY serverEnabledChanged)
    Q_PROPERTY(bool readOnly READ readOnly WRITE setReadOnly NOTIFY readOnlyChanged)
    Q_PROPERTY(bool enableForNewWindows READ enableForNewWindows WRITE setEnableForNewWindows NOTIFY defaultsChanged)
    Q_PROPERTY(bool readOnlyForNewWindows READ readOnlyForNewWindows WRITE setReadOnlyForNewWindows NOTIFY defaultsChanged)
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY stateChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY stateChanged)
    Q_PROPERTY(QString socketPath READ socketPath NOTIFY stateChanged)
    Q_PROPERTY(QString discoveryPath READ discoveryPath NOTIFY stateChanged)
    Q_PROPERTY(QStringList clients READ clients NOTIFY clientsChanged)
    Q_PROPERTY(qint64 pid READ pid CONSTANT)
    // Settings > AI: the program path an MCP client must launch (AppImage
    // path when running from one) and ready-to-copy client configurations.
    Q_PROPERTY(QString binaryPath READ binaryPath CONSTANT)
    Q_PROPERTY(QString clientCommand READ clientCommand CONSTANT)
    Q_PROPERTY(QString clientJson READ clientJson CONSTANT)
    // Connection approval: ask the user before a new client (by
    // clientInfo.name) may use this window. Persisted ai/askBeforeConnect
    // (default true); GCS_MCP_ASK=0|1 overrides it for this run.
    Q_PROPERTY(bool askBeforeConnect READ askBeforeConnect WRITE setAskBeforeConnect NOTIFY askBeforeConnectChanged)
    // Auto-deny after this long without an answer (default 120 s; tests set it lower).
    Q_PROPERTY(int askTimeoutMs READ askTimeoutMs WRITE setAskTimeoutMs NOTIFY approvalChanged)
    Q_PROPERTY(bool approvalPending READ approvalPending NOTIFY approvalChanged)
    Q_PROPERTY(QString pendingClientName READ pendingClientName NOTIFY approvalChanged)
    Q_PROPERTY(QString pendingPurpose READ pendingPurpose NOTIFY approvalChanged)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY approvalChanged)
    Q_PROPERTY(QStringList approvedClients READ approvedClients NOTIFY approvalChanged)
    // AI pause (user decision 2026-12-11): while paused every tool except
    // get_status answers isError "paused"; connections stay open; a call
    // that already started finishes (every tool step is atomic and runs
    // to completion on the GUI thread). Resume sends
    // notifications/tools/list_changed to every session. Per window, not
    // persisted (a new window starts unpaused). UI: the AI indicator next
    // to the GPU load readout + shortcut action "ai_pause".
    Q_PROPERTY(bool paused READ paused WRITE setPaused NOTIFY pausedChanged)
    Q_PROPERTY(int clientCount READ clientCount NOTIFY clientsChanged)
    // While an approval prompt is pending: the application-modal dialog
    // window that blocks input to the main window (null when none). main.qml
    // then shows the prompt in a tool window transient to it.
    Q_PROPERTY(QWindow *blockingModalWindow READ blockingModalWindow NOTIFY blockingModalWindowChanged)

public:
    // args: the app's command line (for --mcp-server=on|off).
    explicit AiControl(const QStringList &args, QObject *parent = nullptr);
    ~AiControl() override;

    // After engine.load(): the main window (activation / title for the
    // discovery file, status) and the tool registry. Starts the server when
    // enabled.
    void attach(QQmlEngine *engine, QObject *rootObject, ToolRegistry *tools, EditCommands *edit);
    // Before the QML engine dies / the window's shutdown sequence (main.qml
    // onClosing; it ends in a raw _exit): closes sessions, removes socket +
    // json. The server never starts again afterwards.
    Q_INVOKABLE void shutdown();

    bool serverEnabled() const { return m_enabled; }
    void setServerEnabled(bool on);
    bool readOnly() const { return m_readOnly; }
    void setReadOnly(bool on);
    bool enableForNewWindows() const;
    void setEnableForNewWindows(bool on);
    bool readOnlyForNewWindows() const;
    void setReadOnlyForNewWindows(bool on);
    QString state() const { return m_state; }
    QString statusText() const;
    QString lastError() const { return m_lastError; }
    QString socketPath() const { return m_socketPath; }
    QString discoveryPath() const { return m_discoveryPath; }
    QStringList clients() const;
    qint64 pid() const;
    static QString binaryPath();
    static QString clientCommand();
    static QString clientJson();
    // Settings > AI: drop the remembered "allow" answers (the next connect
    // of every client name asks again). Connected clients stay connected.
    Q_INVOKABLE void forgetApprovals();

    Q_INVOKABLE void disconnectClients();
    // Settings > AI: the connected clients one by one (McpSocketServer::connections()).
    Q_INVOKABLE QVariantList connections() const;
    Q_INVOKABLE void disconnectClient(const QString &id);

    bool paused() const { return m_paused; }
    void setPaused(bool on);
    Q_INVOKABLE void togglePaused() { setPaused(!m_paused); }
    int clientCount() const { return int(clients().size()); }
    QWindow *blockingModalWindow() const { return m_blockingModal.data(); }
    // Test hook: the next tool call that passes the pause check switches
    // the pause on right before its handler runs (as if the user pressed
    // pause while that step is in flight). The step must still complete;
    // the next call gets "paused".
    Q_INVOKABLE void testPauseDuringNextToolCall() { m_pauseOnNextCall = true; }

    bool askBeforeConnect() const { return m_ask; }
    void setAskBeforeConnect(bool on);
    int askTimeoutMs() const { return m_askTimeoutMs; }
    void setAskTimeoutMs(int ms);
    bool approvalPending() const { return !m_prompts.isEmpty(); }
    QString pendingClientName() const;
    QString pendingPurpose() const;
    int pendingCount() const { return int(m_prompts.size()); }
    QStringList approvedClients() const;
    // Answer the prompt at the head of the queue (the one shown).
    Q_INVOKABLE void allowPending();
    Q_INVOKABLE void denyPending();

    // ToolBackend
    QJsonArray toolList(bool readOnlyMode) const override;
    bool hasTool(const QString &name) const override;
    bool isReadOnlyTool(const QString &name) const override;
    bool readOnlyMode() const override { return m_readOnly; }
    void callTool(quint64 callId, const QString &name, const QJsonObject &args, const CallContext &ctx,
                  std::function<void(const QJsonObject &, const QJsonArray &)> done) override;
    void cancelCall(quint64 callId) override;
    QJsonObject instanceInfo() const override;
    QString instructions() const override;
    QString serverVersion() const override;

signals:
    void serverEnabledChanged();
    void pausedChanged();
    void readOnlyChanged();
    void defaultsChanged();
    void askBeforeConnectChanged();
    void approvalChanged();
    void stateChanged();
    void clientsChanged();
    void blockingModalWindowChanged();
    // First connection of a client session (non-modal notice in main.qml).
    void clientConnected(const QString &clientName);
    // It said (again) what it is here for (tool "introduce").
    void clientIntroduced(const QString &clientName, const QString &purpose);
    void toolCalled(const QString &clientName, const QString &tool, bool ok,
                    const QString &errorCode, qint64 ms);

private slots:
    void onWindowChanged();

private:
    void startServer();
    void stopServer();
    void setState(const QString &state, const QString &error = QString());
    void updateConnectedState();
    void scheduleDiscoveryWrite();
    void writeDiscovery();
    QString projectName() const;
    QString projectPath() const;
    bool projectOpen() const;
    QJsonObject getStatus() const;
    QJsonObject pendingStatus() const;
    void onSessionInitialized(McpSession *session);
    QJsonObject introduce(const QJsonObject &args, const CallContext &ctx);
    QJsonObject pauseGate(const QString &name, const CallContext &ctx);
    void pruneAndArmPrompt();
    void denyHead(const QString &message);

    struct Prompt {
        QPointer<McpSession> session;
        QString clientName;
    };
    QList<Prompt> m_prompts;
    QSet<QString> m_approvedNames;   // this app run only
    QTimer m_promptTimer;
    QTimer m_modalPoll;              // runs only while a prompt is pending
    QPointer<QWindow> m_blockingModal;
    QMetaObject::Connection m_blockingModalConn;
    void refreshBlockingModal();
    bool m_askPurpose = true;   // other tools wait for "introduce"; GCS_MCP_INTRODUCE=0: not (tests)
    bool m_ask = true;
    int m_askTimeoutMs = 120000;

    QPointer<QObject> m_root;
    QPointer<QWindow> m_window;
    ToolRegistry *m_tools = nullptr;
    TimelineQueries *m_queries = nullptr;
    MediaTools *m_media = nullptr;
    AudioTools *m_audio = nullptr;
    BinFrames *m_binFrames = nullptr;
    TranscriptTools *m_transcripts = nullptr;
    StudioTools *m_studio = nullptr;
    ProjectTools *m_project = nullptr;
    QPointer<QQmlEngine> m_engine;
    bool m_paused = false;
    bool m_pauseOnNextCall = false;
    QPointer<EditCommands> m_edit;
    McpSocketServer *m_server = nullptr;

    bool m_enabled = true;
    bool m_readOnly = false;
    bool m_attached = false;
    bool m_shutdown = false;
    QString m_state = QStringLiteral("off");
    QString m_lastError;
    QString m_runtimeDir;
    QString m_socketPath;
    QString m_discoveryPath;
    QString m_instanceId;
    qint64 m_startTime = -1;
    qint64 m_lastActiveMs = 0;
    QTimer m_discoveryTimer;
};

#endif // AICONTROL_H
