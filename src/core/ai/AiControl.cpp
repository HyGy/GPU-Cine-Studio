#include "AiControl.h"
#include "McpSession.h"
#include "McpSocketServer.h"
#include "TimeFmt.h"
#include "TimelineQueries.h"
#include "AudioTools.h"
#include "BinFrames.h"
#include "TranscriptTools.h"
#include "StudioTools.h"
#include "ProjectTools.h"
#include "MediaTools.h"
#include "ToolRegistry.h"
#include "core/BackendManager.h"
#include "core/ProjectSettings.h"
#include "core/edit/EditCommands.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJSValue>
#include <QLoggingCategory>
#include <QMetaProperty>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QSettings>
#include <QUuid>
#include <QWindow>

#include <gst/gst.h>

Q_LOGGING_CATEGORY(lcMcp, "gcs.mcp")

namespace {
const char *kEnableKey = "ai/enableForNewWindows";
const char *kReadOnlyKey = "ai/readOnlyForNewWindows";
const char *kAskKey = "ai/askBeforeConnect";
}

AiControl::AiControl(const QStringList &args, QObject *parent)
    : QObject(parent)
{
    QSettings s;
    m_enabled = s.value(QLatin1String(kEnableKey), true).toBool();
    m_readOnly = s.value(QLatin1String(kReadOnlyKey), false).toBool();
    m_ask = s.value(QLatin1String(kAskKey), true).toBool();
    const QByteArray askEnv = qgetenv("GCS_MCP_ASK");
    if (askEnv == "0") m_ask = false;
    else if (askEnv == "1") m_ask = true;
    m_askPurpose = qgetenv("GCS_MCP_INTRODUCE") != "0";

    const QByteArray env = qgetenv("GCS_MCP_SERVER");
    if (env == "0" || env == "off") m_enabled = false;
    else if (env == "1" || env == "on") m_enabled = true;
    for (const QString &a : args) {
        if (a == QLatin1String("--mcp-server=off")) m_enabled = false;
        else if (a == QLatin1String("--mcp-server=on")) m_enabled = true;
    }

    m_instanceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_startTime = Mcp::procStartTime(QCoreApplication::applicationPid());
    m_lastActiveMs = QDateTime::currentMSecsSinceEpoch();

    m_discoveryTimer.setSingleShot(true);
    m_discoveryTimer.setInterval(250);
    connect(&m_discoveryTimer, &QTimer::timeout, this, &AiControl::writeDiscovery);

    // QGuiApplication has no "modal window changed" signal: poll (cheap)
    // only while an approval prompt is pending, plus on focus changes.
    m_modalPoll.setInterval(250);
    connect(&m_modalPoll, &QTimer::timeout, this, &AiControl::refreshBlockingModal);
    connect(this, &AiControl::approvalChanged, this, [this] {
        if (approvalPending()) m_modalPoll.start();
        else m_modalPoll.stop();
        refreshBlockingModal();
    });
    if (auto *gui = qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
        connect(gui, &QGuiApplication::focusWindowChanged, this, &AiControl::refreshBlockingModal);

    m_promptTimer.setSingleShot(true);
    connect(&m_promptTimer, &QTimer::timeout, this, [this] {
        qCInfo(lcMcp).noquote() << "AI control: no answer within" << m_askTimeoutMs / 1000 << "s, denied";
        denyHead(QStringLiteral("The user did not allow the connection within %1 s (denied automatically). "
                                "Restart the MCP client to ask again.").arg(m_askTimeoutMs / 1000));
    });
}

AiControl::~AiControl()
{
    delete m_binFrames;
    m_binFrames = nullptr;
    delete m_transcripts;
    m_transcripts = nullptr;
    delete m_project;
    m_project = nullptr;
    delete m_studio;
    m_studio = nullptr;
    delete m_audio;
    m_audio = nullptr;
    delete m_queries;
    m_queries = nullptr;
    delete m_media;
    m_media = nullptr;
    if (!m_shutdown) {
        m_shutdown = true;
        m_discoveryTimer.stop();
        delete m_server;   // McpSocketServer::stop() via its destructor
        m_server = nullptr;
        if (!m_discoveryPath.isEmpty()) QFile::remove(m_discoveryPath);
    }
}

qint64 AiControl::pid() const
{
    return QCoreApplication::applicationPid();
}

void AiControl::attach(QQmlEngine *engine, QObject *rootObject, ToolRegistry *tools, EditCommands *edit)
{
    m_engine = engine;
    m_root = rootObject;
    m_window = qobject_cast<QWindow *>(rootObject);
    m_tools = tools;
    m_edit = edit;
    m_attached = true;

    if (m_tools) {
        m_tools->setGate([this](const QString &name, const CallContext &ctx) { return pauseGate(name, ctx); });
        m_tools->registerReadTool(Mcp::getStatusToolSpec(), [this](const QJsonObject &args) {
            Q_UNUSED(args)   // {} enforced by the inputSchema (ToolRegistry)
            return getStatus();
        });
        const QJsonObject introduceSpec = ToolRegistry::loadSpec(QStringLiteral("introduce"));
        if (!introduceSpec.isEmpty())
            m_tools->registerTool(introduceSpec, ToolRegistry::Mode::Read,
                                  [this](const QJsonObject &args, const CallContext &ctx) { return introduce(args, ctx); });
        // Timeline / project / bin read tools (slice 3).
        delete m_queries;
        m_queries = new TimelineQueries(edit, engine, rootObject);
        m_queries->registerTools(m_tools);
        // import_media / add_clip / add_clips / remove_bin_items.
        delete m_media;
        m_media = new MediaTools(edit, engine, rootObject);
        m_media->registerTools(m_tools);
        // analyze_audio.
        delete m_audio;
        m_audio = new AudioTools(edit, m_queries, engine, rootObject);
        m_audio->registerTools(m_tools);
        // get_bin_frames.
        delete m_binFrames;
        m_binFrames = new BinFrames(m_queries, engine);
        m_binFrames->registerTools(m_tools);
        // Transcripts and subtitle tracks.
        delete m_transcripts;
        m_transcripts = new TranscriptTools(edit);
        m_transcripts->registerTools(m_tools);
        // Renders, LUTs, AI models.
        delete m_studio;
        m_studio = new StudioTools(rootObject, m_edit);
        m_studio->registerTools(m_tools);
        // The project file, proxies, the Clip Monitor, timelines to and from files.
        delete m_project;
        m_project = new ProjectTools(m_studio, m_edit);
        m_project->registerTools(m_tools);
    }
    if (m_window) {
        connect(m_window, &QWindow::activeChanged, this, &AiControl::onWindowChanged);
        connect(m_window, &QWindow::windowTitleChanged, this, &AiControl::onWindowChanged);
        if (m_window->isActive()) m_lastActiveMs = QDateTime::currentMSecsSinceEpoch();
    }
    if (m_root) {
        const int idx = m_root->metaObject()->indexOfProperty("isProjectOpen");
        if (idx >= 0) {
            const QMetaProperty p = m_root->metaObject()->property(idx);
            const int slot = metaObject()->indexOfSlot("onWindowChanged()");
            if (p.hasNotifySignal() && slot >= 0)
                connect(m_root, p.notifySignal(), this, metaObject()->method(slot));
        }
    }
    if (m_enabled) startServer();
}

void AiControl::shutdown()
{
    if (m_shutdown) return;
    m_shutdown = true;
    stopServer();
    m_attached = false;
}

// ---------------------------------------------------------------- switches

void AiControl::setServerEnabled(bool on)
{
    if (on == m_enabled) return;
    m_enabled = on;
    emit serverEnabledChanged();
    if (!m_attached) return;
    if (on) startServer();
    else stopServer();
}

void AiControl::setReadOnly(bool on)
{
    if (on == m_readOnly) return;
    m_readOnly = on;
    emit readOnlyChanged();
    if (m_server) m_server->notifyToolsChanged();
    scheduleDiscoveryWrite();
}

void AiControl::setPaused(bool on)
{
    if (on == m_paused) return;
    m_paused = on;
    qCInfo(lcMcp).noquote() << "AI control" << (on ? "paused by the user" : "resumed by the user");
    emit pausedChanged();
    // Resume: tell every client it may continue (the paused error asked it
    // to wait for this notification).
    if (!on && m_server) m_server->notifyToolsChanged();
}

bool AiControl::enableForNewWindows() const
{
    return QSettings().value(QLatin1String(kEnableKey), true).toBool();
}

void AiControl::setEnableForNewWindows(bool on)
{
    QSettings().setValue(QLatin1String(kEnableKey), on);
    emit defaultsChanged();
}

bool AiControl::readOnlyForNewWindows() const
{
    return QSettings().value(QLatin1String(kReadOnlyKey), false).toBool();
}

void AiControl::setReadOnlyForNewWindows(bool on)
{
    QSettings().setValue(QLatin1String(kReadOnlyKey), on);
    emit defaultsChanged();
}

QString AiControl::statusText() const
{
    if (m_state == QLatin1String("off")) return QStringLiteral("AI control is off for this window");
    if (m_state == QLatin1String("error")) return QStringLiteral("AI control error: %1").arg(m_lastError);
    const QStringList c = clients();
    if (c.isEmpty()) return QStringLiteral("Listening at %1").arg(m_socketPath);
    return QStringLiteral("%1 AI client(s): %2").arg(c.size()).arg(c.join(QStringLiteral(", ")));
}

QStringList AiControl::clients() const
{
    return m_server ? m_server->clientNames() : QStringList();
}

QVariantList AiControl::connections() const
{
    return m_server ? m_server->connections() : QVariantList();
}

void AiControl::disconnectClient(const QString &id)
{
    if (m_server) m_server->disconnectClient(id);
}

void AiControl::disconnectClients()
{
    if (m_server) m_server->disconnectAll();
}

void AiControl::setState(const QString &state, const QString &error)
{
    if (state == m_state && error == m_lastError) return;
    m_state = state;
    m_lastError = error;
    emit stateChanged();
}

void AiControl::updateConnectedState()
{
    if (!m_server || !m_server->isListening()) return;
    setState(clients().isEmpty() ? QStringLiteral("listening") : QStringLiteral("connected"));
    emit stateChanged();   // statusText lists the clients
}

// ---------------------------------------------------------------- server

void AiControl::startServer()
{
    if (m_server || m_shutdown) return;
    m_runtimeDir = Mcp::runtimeDir();
    QString err;
    if (!Mcp::ensureRuntimeDir(m_runtimeDir, &err)) {
        qCWarning(lcMcp).noquote() << "AI control: no MCP server:" << err;
        setState(QStringLiteral("error"), err);
        return;
    }
    const qint64 ownPid = pid();
    const QStringList removed = Mcp::cleanupStale(m_runtimeDir, ownPid);
    if (!removed.isEmpty())
        qCInfo(lcMcp).noquote() << "AI control: removed stale files:" << removed.join(QStringLiteral(", "));

    const QString sockPath = Mcp::socketPathFor(m_runtimeDir, ownPid);
    m_server = new McpSocketServer(this, this);
    if (!m_server->start(sockPath, &err)) {
        qCWarning(lcMcp).noquote() << "AI control: no MCP server:" << err;
        delete m_server;
        m_server = nullptr;
        setState(QStringLiteral("error"), err);
        return;
    }
    connect(m_server, &McpSocketServer::clientsChanged, this, [this] {
        emit clientsChanged();
        updateConnectedState();
    });
    connect(m_server, &McpSocketServer::sessionInitialized, this, &AiControl::onSessionInitialized);
    connect(m_server, &McpSocketServer::toolCalled, this,
            [this](const QString &client, const QString &tool, bool ok, const QString &code, qint64 ms) {
        qCInfo(lcMcp).noquote() << "tool" << tool << "by" << client << (ok ? "ok" : "failed:") << code << ms << "ms";
        emit toolCalled(client, tool, ok, code, ms);
    });
    m_socketPath = sockPath;
    m_discoveryPath = Mcp::discoveryPathFor(m_runtimeDir, ownPid);
    writeDiscovery();
    qCInfo(lcMcp).noquote() << "AI control: MCP server listening on" << m_socketPath;
    setState(QStringLiteral("listening"));
}

void AiControl::stopServer()
{
    m_discoveryTimer.stop();
    m_promptTimer.stop();
    const bool hadPrompts = !m_prompts.isEmpty();
    m_prompts.clear();
    if (hadPrompts) emit approvalChanged();
    if (m_server) {
        McpSocketServer *s = m_server;
        m_server = nullptr;
        s->disconnect(this);
        s->stop();
        delete s;
        qCInfo(lcMcp) << "AI control: MCP server stopped";
    }
    if (!m_discoveryPath.isEmpty()) QFile::remove(m_discoveryPath);
    m_socketPath.clear();
    m_discoveryPath.clear();
    emit clientsChanged();
    setState(QStringLiteral("off"));
}

// ---------------------------------------------------------------- approval
//
// Initialize is answered at once (Claude Code and other clients give the
// server only ~30-60 s to start, far less than a user away in another app
// needs); until the user answers, the session gets get_status only and
// isError "approval_pending" for everything else, then list_changed.

void AiControl::setAskBeforeConnect(bool on)
{
    QSettings().setValue(QLatin1String(kAskKey), on);
    if (on == m_ask) return;
    m_ask = on;
    emit askBeforeConnectChanged();
}

void AiControl::setAskTimeoutMs(int ms)
{
    ms = qMax(1000, ms);
    if (ms == m_askTimeoutMs) return;
    m_askTimeoutMs = ms;
    emit approvalChanged();
}

QString AiControl::pendingClientName() const
{
    return m_prompts.isEmpty() ? QString() : m_prompts.first().clientName;
}

QString AiControl::pendingPurpose() const
{
    return m_prompts.isEmpty() || !m_prompts.first().session ? QString() : m_prompts.first().session->purpose();
}

void AiControl::forgetApprovals()
{
    if (m_approvedNames.isEmpty()) return;
    m_approvedNames.clear();
    emit approvalChanged();
}

QString AiControl::binaryPath()
{
    const QString appImage = qEnvironmentVariable("APPIMAGE");
    if (!appImage.isEmpty() && QFile::exists(appImage)) return appImage;
    return QCoreApplication::applicationFilePath();
}

QString AiControl::clientCommand()
{
    QString p = binaryPath();
    if (p.contains(QRegularExpression(QStringLiteral("[^A-Za-z0-9_./+:@%-]"))))
        p = QLatin1Char('\'') + QString(p).replace(QLatin1Char('\''), QStringLiteral("'\\''")) + QLatin1Char('\'');
    return QStringLiteral("claude mcp add --scope local gpu-cine-studio -- %1 --mcp").arg(p);
}

QString AiControl::clientJson()
{
    const QByteArray q = QJsonDocument(QJsonArray{binaryPath()}).toJson(QJsonDocument::Compact);
    // q is ["<path>"]; strip the brackets to get the quoted, escaped string.
    return QStringLiteral("{\"command\": %1, \"args\": [\"--mcp\"]}")
        .arg(QString::fromUtf8(q.mid(1, q.size() - 2)));
}

QStringList AiControl::approvedClients() const
{
    QStringList l = m_approvedNames.values();
    l.sort();
    return l;
}

void AiControl::onSessionInitialized(McpSession *session)
{
    const QString name = session->clientName();
    if (!m_ask || m_approvedNames.contains(name)) {
        qCInfo(lcMcp).noquote() << "AI client connected:" << name;
        emit clientConnected(name);
        return;
    }
    session->setApprovalPending();
    qCInfo(lcMcp).noquote() << "AI client" << name << "waits for the user's approval";
    connect(session, &QObject::destroyed, this, [this] { pruneAndArmPrompt(); }, Qt::QueuedConnection);
    m_prompts.append(Prompt{session, name});
    pruneAndArmPrompt();
    emit approvalChanged();
}

// Drops prompts whose session is gone; (re)starts the timeout for the head.
void AiControl::pruneAndArmPrompt()
{
    const int before = int(m_prompts.size());
    const QPointer<McpSession> oldHead = m_prompts.isEmpty() ? nullptr : m_prompts.first().session;
    for (int i = int(m_prompts.size()) - 1; i >= 0; --i)
        if (!m_prompts.at(i).session) m_prompts.removeAt(i);
    if (m_prompts.isEmpty()) {
        m_promptTimer.stop();
    } else if (!m_promptTimer.isActive() || m_prompts.first().session != oldHead) {
        m_promptTimer.start(m_askTimeoutMs);
    }
    if (int(m_prompts.size()) != before) emit approvalChanged();
}

void AiControl::allowPending()
{
    pruneAndArmPrompt();
    if (m_prompts.isEmpty()) return;
    const QString name = m_prompts.first().clientName;
    m_approvedNames.insert(name);
    // Every queued session of the same client is allowed with it.
    for (int i = int(m_prompts.size()) - 1; i >= 0; --i) {
        if (m_prompts.at(i).clientName != name) continue;
        if (McpSession *s = m_prompts.at(i).session) s->approve();
        m_prompts.removeAt(i);
    }
    m_promptTimer.stop();
    qCInfo(lcMcp).noquote() << "AI client connected:" << name << "(allowed by the user)";
    emit clientConnected(name);
    emit clientsChanged();
    updateConnectedState();
    pruneAndArmPrompt();
    emit approvalChanged();
}

void AiControl::denyPending()
{
    denyHead(QStringLiteral("The user denied this AI client's connection to this GPU Cine Studio window. "
                            "Restart the MCP client to ask again."));
}

void AiControl::denyHead(const QString &message)
{
    pruneAndArmPrompt();
    if (m_prompts.isEmpty()) return;
    const Prompt p = m_prompts.takeFirst();
    m_promptTimer.stop();
    qCInfo(lcMcp).noquote() << "AI client" << p.clientName << "denied";
    if (p.session) p.session->deny(message);
    pruneAndArmPrompt();
    emit approvalChanged();
}

QJsonObject AiControl::pendingStatus() const
{
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("appReachable"), true},
        {QStringLiteral("approval"), QStringLiteral("pending")},
        {QStringLiteral("message"), QStringLiteral("Waiting for the user to allow this AI client in the GPU Cine Studio "
                                                   "window. Other tools return approval_pending until then.")},
        {QStringLiteral("app"), QJsonObject{{QStringLiteral("name"), QStringLiteral("GPU Cine Studio")},
                                            {QStringLiteral("version"), serverVersion()},
                                            {QStringLiteral("pid"), double(pid())}}},
    };
}

// ---------------------------------------------------------------- discovery

void AiControl::onWindowChanged()
{
    if (m_window && m_window->isActive()) m_lastActiveMs = QDateTime::currentMSecsSinceEpoch();
    scheduleDiscoveryWrite();
}

void AiControl::scheduleDiscoveryWrite()
{
    if (m_server) m_discoveryTimer.start();
}

bool AiControl::projectOpen() const
{
    return m_root && m_root->property("isProjectOpen").toBool();
}

QString AiControl::projectName() const
{
    if (!projectOpen()) return QString();
    return ProjectSettings::value(QStringLiteral("project/name")).toString();
}

QString AiControl::projectPath() const
{
    if (!projectOpen()) return QString();
    const QString loc = ProjectSettings::value(QStringLiteral("project/location")).toString();
    const QString file = ProjectSettings::value(QStringLiteral("project/fileName")).toString();
    if (loc.isEmpty() || file.isEmpty()) return QString();
    return loc + QLatin1Char('/') + file;
}

void AiControl::writeDiscovery()
{
    if (!m_server || m_discoveryPath.isEmpty()) return;
    Mcp::InstanceInfo i;
    i.pid = pid();
    i.startTime = m_startTime;
    i.instanceId = m_instanceId;
    i.appVersion = serverVersion();
    i.socket = m_socketPath;
    i.lastActiveMs = m_lastActiveMs;
    i.projectName = projectName();
    i.projectPath = projectPath();
    i.windowTitle = m_window ? m_window->title() : QString();
    i.readOnly = m_readOnly;
    QString err;
    if (!Mcp::writeFileAtomic(m_discoveryPath, QJsonDocument(Mcp::discoveryJson(i)).toJson(QJsonDocument::Compact), &err))
        qCWarning(lcMcp).noquote() << "AI control: discovery file:" << err;
}

// ---------------------------------------------------------------- ToolBackend

QJsonArray AiControl::toolList(bool readOnlyMode) const
{
    return m_tools ? m_tools->list(readOnlyMode) : QJsonArray{Mcp::getStatusToolSpec()};
}

bool AiControl::hasTool(const QString &name) const
{
    return m_tools && m_tools->has(name);
}

bool AiControl::isReadOnlyTool(const QString &name) const
{
    return m_tools && m_tools->isReadOnly(name);
}

void AiControl::callTool(quint64 callId, const QString &name, const QJsonObject &args, const CallContext &ctx,
                         std::function<void(const QJsonObject &, const QJsonArray &)> done)
{
    if (!m_tools) {
        done(EditCommands::error(QStringLiteral("no_project"), QStringLiteral("Tools are not available.")), {});
        return;
    }
    if (ctx.approvalPending) {
        // McpSession only lets these two through while approval is pending.
        if (name == QLatin1String("introduce")) {
            done(introduce(args, ctx), {});
            return;
        }
        done(name == QLatin1String("get_status") ? pendingStatus()
                                                 : EditCommands::error(QStringLiteral("approval_pending"),
                                                                       QStringLiteral("Not allowed yet.")),
             {});
        return;
    }
    // The AI pause is checked by the registry's gate (pauseGate()) when the
    // call STARTS - a call still waiting in the edit queue is refused too.
    m_tools->call(name, args, ctx, [done](const QJsonObject &r) {
        // A tool may hand extra MCP content items (preview_frame: images)
        // back under "_content"; they are not part of the structured result.
        const QString k = QStringLiteral("_content");
        if (!r.contains(k)) { done(r, {}); return; }
        QJsonObject plain = r;
        plain.remove(k);
        done(plain, r.value(k).toArray());
    }, callId);
}

void AiControl::cancelCall(quint64 callId)
{
    if (m_tools) m_tools->cancel(callId);
}

// Shown as plain text only: it is what the client says of itself.
QJsonObject AiControl::introduce(const QJsonObject &args, const CallContext &ctx)
{
    const QString text = Mcp::oneLine(args.value(QStringLiteral("purpose")).toString(), 120);
    if (text.isEmpty())
        return EditCommands::error(QStringLiteral("invalid_argument"),
                                   QStringLiteral("purpose: say in a few words what you are here for."));
    McpSession *s = m_server ? m_server->session(ctx.sessionId) : nullptr;
    if (s && s->purpose() != text) {
        s->setPurpose(text);
        qCInfo(lcMcp).noquote() << "AI client" << s->clientName() << "is here for:" << text;
        emit clientsChanged();
        if (s->isApprovalPending()) emit approvalChanged();
        else emit clientIntroduced(s->clientName(), text);
    }
    QJsonObject r{{QStringLiteral("ok"), true}, {QStringLiteral("purpose"), text}};
    if (ctx.approvalPending) r.insert(QStringLiteral("approval"), QStringLiteral("pending"));
    return r;
}

QJsonObject AiControl::pauseGate(const QString &name, const CallContext &ctx)
{
    // Only MCP sessions (the test API's "tool" command has no session).
    if (ctx.sessionId.isEmpty() || name == QLatin1String("get_status") || name == QLatin1String("introduce")) return {};
    if (m_paused)
        return EditCommands::error(
            QStringLiteral("paused"),
            QStringLiteral("The user paused AI control of this GPU Cine Studio window. Do not retry now and do "
                           "not work around it: wait for notifications/tools/list_changed (sent when the user "
                           "resumes), then continue. get_status still works and reports paused:true."),
            QJsonObject{{QStringLiteral("paused"), true}});
    const McpSession *s = m_askPurpose && m_server ? m_server->session(ctx.sessionId) : nullptr;
    if (s && s->purpose().isEmpty())
        return EditCommands::error(
            QStringLiteral("introduce_first"),
            QStringLiteral("Call the tool `introduce` first, with your role and task in a few words in `purpose` "
                           "(the user sees it next to your connection), then repeat this call."));
    if (m_pauseOnNextCall) {
        // Test hook: the pause arrives while this step is in flight; the
        // step still runs to completion.
        m_pauseOnNextCall = false;
        setPaused(true);
    }
    return {};
}

QJsonObject AiControl::instanceInfo() const
{
    return QJsonObject{
        {QStringLiteral("pid"), double(pid())},
        {QStringLiteral("instanceId"), m_instanceId},
        {QStringLiteral("projectName"), projectName()},
        {QStringLiteral("projectPath"), projectPath()},
        {QStringLiteral("windowTitle"), m_window ? m_window->title() : QString()},
    };
}

QString AiControl::instructions() const
{
    return QStringLiteral(
        "GPU Cine Studio video editor. FIRST call introduce with your role and task in a few words (the user sees who is connected and why; "
        "other tools return `introduce_first` until then), again when the task changes. You control ONE window (pid and project are in every result's "
        "`instance`); get_status lists other windows - a client started with `gpu-cine-studio --mcp "
        "--pid N` controls window N. Times: seconds (*_s), timecode \"HH:MM:SS:FF\" (*_tc) or frame "
        "number (*_frame), always at the PROJECT frame rate (playback.fps in get_status - never assume "
        "23.976/29.97/30), counted from the timeline start and snapped to whole frames; results echo "
        "seconds, timecode, frame and fps. Send numbers as JSON numbers, not strings. Move the "
        "playhead with set_playhead, play and pause with set_playback; animate effect parameters with set_keyframes (volume is a LINEAR "
        "gain: 1.0 = 0 dB). To SEE the result use preview_frame (images of the composited preview: effects, "
        "transitions and keyframes included; the playhead is put back). For a full overview or review of the "
        "timeline call get_timeline ONCE (compact array rows, one time unit - frames at the project fps by default - "
        "all tracks, clips, transitions, effects, media); use list_clips / get_clip / list_keyframes / list_transitions "
        "(paged) for details. add_transition / set_transition / remove_transition edit the overlap of two touching clips. move_clips and trim_clip move clips and their edges to any free time. Ids are the model's (clipId, trackId like V1/A2, effect id). Every edit result has `revision`; pass "
        "expectedRevision to make an edit fail with `conflict` when the timeline changed since you "
        "read it. AI edits appear in the user's undo history as \"AI: <label>\" and can be undone "
        "with the undo tool. Error `busy` (project loading, rebuild running) means retry after "
        "details.retryAfterMs. Error `paused`: the user paused AI control - stop and wait for "
        "notifications/tools/list_changed before calling tools again. Error `approval_pending`: the user has not allowed this client in the app "
        "window yet - tell the user, then retry after notifications/tools/list_changed. Read before you edit. To use new media: import_media (files / folders into the bin, not undoable; an import of more than 25 items "
        "returns only counts, roots and folders unless listItems:true - list_bin_items gives the tree), then add_clip "
        "(bin item onto EMPTY timeline space; video with audio becomes a linked pair) or, for several clips, add_clips "
        "(one atomic call and ONE undo step, after_previous chains clips back to back); video:false / audio:false place only one part of a video file; both can add effects at "
        "placement (effects / copyEffectsFromClipId, which copies the effect list only) and return the new effect ids. "
        "A clip's colour grade (Colour tab, a node graph: correctors, LUTs, parallel/layer mixers and links from src to out) "
        "is separate from its effect list: get_clip shows it as `grade`, "
        "get_timeline as `grades`, set_clip_grade writes it (clipId \"@timeline\": the grade of the whole timeline); it always runs AFTER the effect list. To make shots look alike use the "
        "Gallery: save_still keeps the picture and grade of a good shot, compare_still shows it beside another shot with the colour levels of both, "
        "adjust with set_clip_grade and compare again; numbers of a grade can change over the clip: set_keyframes / list_keyframes / "
        "remove_keyframes with effectId \"grade\" and param \"<node id>/<parameter>\", e.g. \"n1/windows[0].pan\"; apply_still copies a still's grade. remove_bin_items drops bin "
        "entries only (never files on disk), refuses with conflict / in_use while a timeline clip uses them, and is not undoable. "
        "A project can hold MULTIPLE timelines: list_timelines shows them, switch_timeline / create_timeline / rename_timeline / "
        "delete_timeline / set_timeline_settings manage them (each timeline has its own profile and clip fitting), and every other tool acts on the ACTIVE timeline (get_timeline reports it as timelineId / timelineName). "
        "To HEAR use analyze_audio: loudness, clipping and silences of a clip, a bin item or the whole mix, and beat times to cut to music (include beats). "
        "To SEE footage before you use it take get_bin_frames: pictures of a bin file over its length, or one of every file in a folder. "
        "What is SAID in the footage: get_transcript (text with times of a bin file), search_transcripts (where something is said, in the files and on the timeline); "
        "set_clip_speed: a clip faster or slower (2 = twice as fast), the sound keeps its pitch; startTime and duration count the timeline, sourceIn / sourceOut, keyframes and transcripts the file. "
        "To make the video FILE: get_render_settings (what can be chosen), start_render, get_render_jobs. LUTs of the project: list_luts, manage_lut. AI models of the program: list_ai_models, manage_ai_model (the user confirms downloads and deletions); auto_colour lets one of them (AutoLUT, DeepLPF) make a first look for a clip; track_window makes a window follow what is in it; objects belong to the recordings: list_objects, add_object_point selects one in the picture by a click, track_object follows it through the recording, change_object renames or deletes it; set_object_mask makes a node of a grade change only an object, follow_object makes a title move with one. "
        "transcribe makes the missing ones in the background with the user's own speech model. Subtitle tracks (S1 ...) lie over the picture tracks: create_subtitles "
        "makes one from the transcripts following the cut, or from lines you give (e.g. a translation of get_subtitles); after cutting or moving clips call edit_subtitles with update:true.");
}

QString AiControl::serverVersion() const
{
    return QStringLiteral(APP_VERSION);
}

QJsonObject AiControl::getStatus() const
{
    gchar *gstVer = gst_version_string();
    const QString gst = QString::fromUtf8(gstVer);
    g_free(gstVer);

    const bool open = projectOpen();
    QJsonObject project{{QStringLiteral("open"), open}};
    if (open) {
        project.insert(QStringLiteral("name"), projectName());
        project.insert(QStringLiteral("path"), projectPath());
        // main.qml's own check (the same one the quit/close guard uses):
        // compares the serialized project against the last saved state.
        QVariant unsaved;
        if (m_root && QMetaObject::invokeMethod(m_root, "hasUnsavedChanges", Qt::DirectConnection,
                                                Q_RETURN_ARG(QVariant, unsaved))) {
            if (unsaved.userType() == qMetaTypeId<QJSValue>()) unsaved = unsaved.value<QJSValue>().toVariant();
            project.insert(QStringLiteral("unsaved"), unsaved.toBool());
        }
    }

    const double fps = TimelineQueries::projectFps();
    QObject *eng = TimelineQueries::timelineEngine(m_root);
    double pos = 0;
    QJsonObject playback{{QStringLiteral("playing"), false}};
    if (eng) {
        playback.insert(QStringLiteral("playing"), eng->property("playing").toBool());
        pos = eng->property("position").toLongLong() / 1000.0;
    }
    playback.insert(QStringLiteral("position_s"), pos);
    playback.insert(QStringLiteral("positionFrame"), double(TimeFmt::frameOf(pos, fps)));
    playback.insert(QStringLiteral("position_tc"), TimeFmt::timecode(pos, fps));
    playback.insert(QStringLiteral("fps"), fps);
    playback.insert(QStringLiteral("fpsText"), QString::number(fps, 'g', 10));
    // What trim_to_playhead / split at the playhead act on.
    if (QObject *panel = m_edit ? m_edit->timelinePanel() : nullptr) {
        playback.insert(QStringLiteral("activeTrackId"), panel->property("activeTrackId").toString());
        playback.insert(QStringLiteral("splitAllTracksMode"), panel->property("splitAllTracksMode").toBool());
    }

    // The decoder actually in use is the top bar's choice
    // (Backend.preferredDecoder); "cpu" = CPU mode (no GPU anywhere).
    QString decoder;
    if (m_engine) {
        const int id = qmlTypeId("VideoEditor", 1, 0, "Backend");
        if (id >= 0)
            if (auto *b = m_engine->singletonInstance<BackendManager *>(id)) decoder = b->preferredDecoder();
    }
    if (decoder.isEmpty()) decoder = ProjectSettings::value(QStringLiteral("project/decoder")).toString();
    QJsonObject mode{
        {QStringLiteral("glTimeline"), eng ? eng->property("glMode").toBool() : false},
        {QStringLiteral("decoder"), decoder},
        {QStringLiteral("cpuOnly"), decoder == QLatin1String("cpu")},
    };
    const QString ws = m_root ? m_root->property("currentWorkspace").toString() : QString();
    QJsonObject preview{
        {QStringLiteral("available"), open && eng != nullptr
                                          && (ws == QLatin1String("Editing") || ws == QLatin1String("Effects")
                                              || ws == QLatin1String("Colour"))},
        {QStringLiteral("minimized"), m_window ? m_window->visibility() == QWindow::Minimized : false},
        {QStringLiteral("probeActive"), m_tools && m_tools->previewProbeActive()},
    };

    QJsonValue busy = QJsonValue::Null;
    if (m_edit) {
        const QString reason = m_edit->busyReason();
        if (!reason.isEmpty()) busy = reason;
    }

    QJsonArray others;
    for (const Mcp::InstanceInfo &i : Mcp::liveInstances(m_runtimeDir.isEmpty() ? Mcp::runtimeDir() : m_runtimeDir, pid())) {
        others.append(QJsonObject{
            {QStringLiteral("pid"), double(i.pid)},
            {QStringLiteral("projectName"), i.projectName},
            {QStringLiteral("lastActive"),
             QDateTime::fromMSecsSinceEpoch(i.lastActiveMs).toString(Qt::ISODateWithMs)},
        });
    }

    // What the user is working on: the timeline selection, and on the Colour
    // workspace the clip being graded (= the selected clip) and its node.
    QJsonObject selection{{QStringLiteral("clipId"), QString()}, {QStringLiteral("clipIds"), QJsonArray()}};
    if (QObject *panel = m_edit ? m_edit->timelinePanel() : nullptr) {
        selection.insert(QStringLiteral("clipId"), panel->property("selectedClipId").toString());
        QVariant ids = panel->property("selectedClipIds");
        if (ids.userType() == qMetaTypeId<QJSValue>()) ids = ids.value<QJSValue>().toVariant();
        selection.insert(QStringLiteral("clipIds"), QJsonArray::fromStringList(ids.toStringList()));
    }
    QJsonValue colour = QJsonValue::Null;
    if (ws == QLatin1String("Colour")) {
        QObject *ne = m_root ? m_root->findChild<QObject *>(QStringLiteral("nodeEditor")) : nullptr;
        colour = QJsonObject{
            {QStringLiteral("clipId"), ne ? ne->property("clipId").toString() : QString()},     // "@timeline" = the whole timeline's grade
            {QStringLiteral("nodeId"), ne ? ne->property("selectedNodeId").toString() : QString()},
        };
    }

    QJsonObject r{
        {QStringLiteral("ok"), true},
        {QStringLiteral("appReachable"), true},
        {QStringLiteral("app"), QJsonObject{{QStringLiteral("name"), QStringLiteral("GPU Cine Studio")},
                                            {QStringLiteral("version"), serverVersion()},
                                            {QStringLiteral("pid"), double(pid())},
                                            {QStringLiteral("gstreamer"), gst},
                                            {QStringLiteral("qt"), QString::fromLatin1(qVersion())}}},
        {QStringLiteral("approval"), m_ask ? QStringLiteral("allowed") : QStringLiteral("not_required")},
        {QStringLiteral("paused"), m_paused},
        {QStringLiteral("aiControl"), QJsonObject{{QStringLiteral("readOnly"), m_readOnly},
                                                  {QStringLiteral("paused"), m_paused},
                                                  {QStringLiteral("clients"), QJsonArray::fromStringList(clients())}}},
        {QStringLiteral("project"), project},
        {QStringLiteral("workspace"), ws},
        {QStringLiteral("selection"), selection},
        {QStringLiteral("colour"), colour},
        {QStringLiteral("busy"), QJsonObject{{QStringLiteral("reason"), busy}}},
        {QStringLiteral("playback"), playback},
        {QStringLiteral("revision"), double(m_edit ? m_edit->revision() : 0)},
        {QStringLiteral("mode"), mode},
        {QStringLiteral("preview"), preview},
        {QStringLiteral("otherInstances"), others},
    };
    if (m_paused)
        r.insert(QStringLiteral("message"),
                 QStringLiteral("The user paused AI control of this window. Every tool except get_status and introduce returns "
                                "`paused`; wait for notifications/tools/list_changed."));
    if (!others.isEmpty())
        r.insert(QStringLiteral("hint"),
                 QStringLiteral("This client controls pid %1 only. Start the client with `gpu-cine-studio --mcp --pid N` "
                                "to work on another window.").arg(pid()));
    return r;
}

void AiControl::refreshBlockingModal()
{
    QWindow *w = approvalPending() ? QGuiApplication::modalWindow() : nullptr;
    if (w == m_window) w = nullptr;
    if (w == m_blockingModal.data()) return;
    disconnect(m_blockingModalConn);
    m_blockingModal = w;
    if (w)
        m_blockingModalConn = connect(w, &QObject::destroyed, this, [this] {
            m_blockingModal = nullptr;
            emit blockingModalWindowChanged();
        });
    emit blockingModalWindowChanged();
}
