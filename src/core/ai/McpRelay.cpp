#include "McpRelay.h"
#include "McpCommon.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QSocketNotifier>
#include <QTimer>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace {

const char *kRelayInit = "__relay_init__";
const char *kRelayTools = "__relay_tools__";

void logLine(const QString &s)
{
    const QByteArray b = "[gcs-mcp] " + s.toLocal8Bit() + "\n";
    ssize_t r = ::write(STDERR_FILENO, b.constData(), size_t(b.size()));
    (void)r;
}

void messageHandler(QtMsgType, const QMessageLogContext &, const QString &msg)
{
    logLine(msg);
}

class Relay : public QObject {
public:
    Relay(const QString &dir, qint64 fixedPid, const QString &socketOverride, const QString &version)
        : m_dir(dir), m_fixedPid(fixedPid), m_socketOverride(socketOverride), m_version(version)
    {
        m_stdin = new QSocketNotifier(STDIN_FILENO, QSocketNotifier::Read, this);
        connect(m_stdin, &QSocketNotifier::activated, this, [this] { readStdin(); });

        m_sock = new QLocalSocket(this);
        connect(m_sock, &QLocalSocket::connected, this, [this] { onConnected(); });
        connect(m_sock, &QLocalSocket::disconnected, this, [this] { onDisconnected(); });
        connect(m_sock, &QLocalSocket::readyRead, this, [this] { readApp(); });
        connect(m_sock, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError) { onError(); });

        m_retry.setSingleShot(true);
        m_retry.setInterval(2000);
        connect(&m_retry, &QTimer::timeout, this, [this] { scan(); });
        QTimer::singleShot(0, this, [this] { scan(); });
    }

private:
    struct InFlight {
        QJsonValue id;
        QString method;
        QString tool;
    };

    // ------------------------------------------------------------ output
    void toClient(const QJsonObject &msg) { toClientRaw(Mcp::encode(msg)); }
    void toClientRaw(const QByteArray &line)
    {
        const char *p = line.constData();
        size_t left = size_t(line.size());
        while (left > 0) {
            const ssize_t n = ::write(STDOUT_FILENO, p, left);
            if (n < 0) {
                if (errno == EINTR) continue;
                logLine(QStringLiteral("stdout closed, exiting"));
                QCoreApplication::exit(0);
                return;
            }
            p += n;
            left -= size_t(n);
        }
    }
    void toApp(const QJsonObject &msg)
    {
        m_sock->write(Mcp::encode(msg));
        m_sock->flush();
    }

    // ------------------------------------------------------------ connecting
    QString socketFor(qint64 pid) const { return Mcp::socketPathFor(m_dir, pid); }

    void armRetry()
    {
        // A denial holds for that app instance only: it is never asked again
        // (no prompt spam), but once it has quit - or another instance runs -
        // the relay connects to that one, which asks again.
        if (!m_live) m_retry.start();
    }

    void scan()
    {
        if (m_live || m_sock->state() != QLocalSocket::UnconnectedState) return;
        m_candidates.clear();
        // Forget the denials of instances that have quit.
        for (auto it = m_deniedInstances.begin(); it != m_deniedInstances.end();) {
            if (Mcp::isLiveInstance(it.key(), it.value())) { ++it; continue; }
            logLine(QStringLiteral("pid %1 (which denied the connection) has quit").arg(it.key()));
            it = m_deniedInstances.erase(it);
        }
        if (m_deniedInstances.isEmpty()) m_denied = false;
        if (!m_socketOverride.isEmpty()) {
            connectTo(m_fixedPid, m_socketOverride, {});
            return;
        }
        if (m_dir.isEmpty()) { armRetry(); return; }
        if (m_fixedPid > 0) {
            if (m_deniedInstances.contains(m_fixedPid)) { armRetry(); return; }   // it said no; wait for it to quit
            const QString path = socketFor(m_fixedPid);
            if (!QFileInfo::exists(path)) { armRetry(); return; }
            Mcp::InstanceInfo info;
            if (auto i = Mcp::readDiscovery(Mcp::discoveryPathFor(m_dir, m_fixedPid))) info = *i;
            connectTo(m_fixedPid, path, info);
            return;
        }
        if (m_pinnedPid > 0 && !m_deniedInstances.contains(m_pinnedPid)
                && Mcp::isLiveInstance(m_pinnedPid, m_pinnedStartTime)) {
            // Pinned for as long as it lives (its AI control may be off now).
            const QString path = socketFor(m_pinnedPid);
            if (!QFileInfo::exists(path)) { armRetry(); return; }
            Mcp::InstanceInfo info;
            if (auto i = Mcp::readDiscovery(Mcp::discoveryPathFor(m_dir, m_pinnedPid))) info = *i;
            connectTo(m_pinnedPid, path, info);
            return;
        }
        m_candidates = Mcp::liveInstances(m_dir);
        tryNextCandidate();
    }

    void tryNextCandidate()
    {
        while (!m_candidates.isEmpty()) {
            const Mcp::InstanceInfo info = m_candidates.takeFirst();
            if (m_deniedInstances.contains(info.pid)) continue;   // it said no
            const QString path = info.socket.isEmpty() ? socketFor(info.pid) : info.socket;
            if (!QFileInfo::exists(path)) continue;
            connectTo(info.pid, path, info);
            return;
        }
        armRetry();
    }

    void connectTo(qint64 pid, const QString &path, const Mcp::InstanceInfo &info)
    {
        m_targetPid = pid;
        m_targetInfo = info;
        m_sock->connectToServer(path);
    }

    void onError()
    {
        if (m_live) {
            // Disconnect handling runs in onDisconnected (also emitted).
            armRetry();
            return;
        }
        if (m_sock->state() != QLocalSocket::UnconnectedState) m_sock->abort();
        if (!m_candidates.isEmpty()) {
            QTimer::singleShot(0, this, [this] { tryNextCandidate(); });
            return;
        }
        armRetry();
    }

    void onConnected()
    {
        m_retry.stop();
        m_denied = false;      // a different instance (denied ones are skipped)
        m_candidates.clear();
        m_live = true;
        m_appReader.clear();
        m_toolReadOnly.clear();
        if (m_targetPid != m_pinnedPid) {
            if (m_pinnedPid > 0 && m_fixedPid <= 0) {
                m_editsBlocked = true;
                logLine(QStringLiteral("re-pinned from pid %1 to pid %2: edit tools blocked until a read succeeds")
                            .arg(m_pinnedPid).arg(m_targetPid));
            }
            m_pinnedPid = m_targetPid;
        }
        m_pinnedStartTime = m_targetInfo.startTime > 0 ? m_targetInfo.startTime : Mcp::procStartTime(m_pinnedPid);
        m_pinnedProject = m_targetInfo.projectName;
        logLine(QStringLiteral("connected to pid %1 (%2)").arg(m_pinnedPid).arg(m_sock->fullServerName()));
        if (m_clientInitSeen) {
            toApp(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                              {QStringLiteral("id"), QString::fromLatin1(kRelayInit)},
                              {QStringLiteral("method"), QStringLiteral("initialize")},
                              {QStringLiteral("params"), m_clientInit}});
        }
    }

    void onDisconnected()
    {
        if (!m_live) { armRetry(); return; }
        m_live = false;
        logLine(QStringLiteral("pid %1 closed the connection").arg(m_pinnedPid));
        const QString msg = m_denied ? m_deniedMessage : notRunningMessage();
        const QString code = m_denied ? QStringLiteral("connection_denied") : QStringLiteral("app_not_running");
        for (const InFlight &f : std::as_const(m_inflight)) {
            if (f.method == QLatin1String("tools/call")) {
                toClient(Mcp::response(f.id, Mcp::toolResult(
                    Mcp::toolError(code, msg), true, m_clientVersion)));
            } else {
                toClient(Mcp::errorResponse(f.id, -32000, QStringLiteral("GPU Cine Studio closed the connection")));
            }
        }
        m_inflight.clear();
        m_appReader.clear();
        m_toolReadOnly.clear();
        if (m_clientInitSeen) toClient(Mcp::notification(QStringLiteral("notifications/tools/list_changed")));
        armRetry();
    }

    // ------------------------------------------------------------ app -> client
    void readApp()
    {
        m_appReader.append(m_sock->readAll());
        QByteArray line;
        while (m_live && m_appReader.next(&line)) fromApp(line);
        if (m_appReader.overflow()) {
            logLine(QStringLiteral("oversized line from the app, dropping the connection"));
            m_sock->abort();
        }
    }

    void fromApp(const QByteArray &line)
    {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            logLine(QStringLiteral("unparsable line from the app ignored"));
            return;
        }
        const QJsonObject o = doc.object();
        const QJsonValue id = o.value(QStringLiteral("id"));
        if (id.isString() && id.toString() == QLatin1String(kRelayInit)) {
            if (o.contains(QStringLiteral("error"))) {
                logLine(QStringLiteral("app refused the replayed initialize: %1")
                            .arg(QString::fromUtf8(line.left(300))));
                return;
            }
            toApp(Mcp::notification(QStringLiteral("notifications/initialized")));
            fetchTools(true);
            return;
        }
        if (id.isString() && id.toString() == QLatin1String(kRelayTools)) {
            m_toolReadOnly.clear();
            for (const QJsonValue &t : o.value(QStringLiteral("result")).toObject().value(QStringLiteral("tools")).toArray()) {
                const QJsonObject to = t.toObject();
                m_toolReadOnly.insert(to.value(QStringLiteral("name")).toString(),
                                      to.value(QStringLiteral("annotations")).toObject()
                                          .value(QStringLiteral("readOnlyHint")).toBool());
            }
            if (m_notifyAfterTools) {
                m_notifyAfterTools = false;
                toClient(Mcp::notification(QStringLiteral("notifications/tools/list_changed")));
            }
            return;
        }
        if (id.isNull() && o.contains(QStringLiteral("error"))) {
            // Connection-level refusal ("too many AI clients", "connection denied").
            const QJsonObject e = o.value(QStringLiteral("error")).toObject();
            logLine(QStringLiteral("app: %1").arg(e.value(QStringLiteral("message")).toString()));
            if (e.value(QStringLiteral("data")).toObject().value(QStringLiteral("code")).toString()
                == QLatin1String("connection_denied")) {
                m_denied = true;
                m_deniedPid = m_pinnedPid;
                m_deniedInstances.insert(m_pinnedPid, m_pinnedStartTime);
                m_deniedMessage = e.value(QStringLiteral("message")).toString();
                logLine(QStringLiteral("the user denied the connection to pid %1: not asking it again; "
                                       "an app started later is asked").arg(m_pinnedPid));
            }
            return;
        }
        if (!o.contains(QStringLiteral("method")) && (id.isString() || id.isDouble())) {
            const InFlight f = m_inflight.take(Mcp::idKey(id));
            if (f.method == QLatin1String("initialize")) {
                const QString v = o.value(QStringLiteral("result")).toObject()
                                      .value(QStringLiteral("protocolVersion")).toString();
                if (!v.isEmpty()) m_clientVersion = v;
            }
            if (m_editsBlocked && f.method == QLatin1String("tools/call") && m_toolReadOnly.value(f.tool, false)
                && o.contains(QStringLiteral("result"))
                && !o.value(QStringLiteral("result")).toObject().value(QStringLiteral("isError")).toBool()) {
                m_editsBlocked = false;
                logLine(QStringLiteral("read on pid %1 succeeded: edit tools allowed again").arg(m_pinnedPid));
            }
        } else if (o.value(QStringLiteral("method")).toString() == QLatin1String("notifications/tools/list_changed")) {
            fetchTools(false);
        }
        toClientRaw(line + '\n');
    }

    void fetchTools(bool notifyClient)
    {
        m_notifyAfterTools = m_notifyAfterTools || notifyClient;
        toApp(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                          {QStringLiteral("id"), QString::fromLatin1(kRelayTools)},
                          {QStringLiteral("method"), QStringLiteral("tools/list")}});
    }

    // ------------------------------------------------------------ client -> app
    void readStdin()
    {
        char buf[65536];
        const ssize_t n = ::read(STDIN_FILENO, buf, sizeof buf);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) return;
        if (n <= 0) {
            m_stdin->setEnabled(false);
            logLine(QStringLiteral("stdin closed, exiting"));
            if (m_live) m_sock->flush();
            QCoreApplication::exit(0);
            return;
        }
        m_inReader.append(QByteArray(buf, int(n)));
        QByteArray line;
        while (m_inReader.next(&line)) fromClient(line);
        if (m_inReader.overflow()) {
            logLine(QStringLiteral("client line longer than 4 MiB, exiting"));
            QCoreApplication::exit(1);
        }
    }

    void fromClient(const QByteArray &line)
    {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
        if (err.error != QJsonParseError::NoError) {
            toClient(Mcp::errorResponse(QJsonValue::Null, -32700, QStringLiteral("parse error: %1").arg(err.errorString())));
            return;
        }
        if (doc.isArray()) {
            toClient(Mcp::errorResponse(QJsonValue::Null, -32600, QStringLiteral("batching not supported")));
            return;
        }
        if (!doc.isObject()) {
            toClient(Mcp::errorResponse(QJsonValue::Null, -32600, QStringLiteral("invalid request: not a JSON object")));
            return;
        }
        const QJsonObject o = doc.object();
        const QJsonValue id = o.value(QStringLiteral("id"));
        const bool isRequest = o.contains(QStringLiteral("id")) && o.contains(QStringLiteral("method"));
        const QString method = o.value(QStringLiteral("method")).toString();
        if (id.isString() && (id.toString() == QLatin1String(kRelayInit) || id.toString() == QLatin1String(kRelayTools))) {
            toClient(Mcp::errorResponse(id, -32600, QStringLiteral("request id %1 is reserved").arg(id.toString())));
            return;
        }
        const QJsonObject params = o.value(QStringLiteral("params")).toObject();
        if (isRequest && method == QLatin1String("initialize")) {
            m_clientInit = params;
            m_clientInitSeen = true;
            m_clientVersion = Mcp::negotiateVersion(params.value(QStringLiteral("protocolVersion")).toString());
        }

        if (m_live) {
            if (isRequest && method == QLatin1String("tools/call")) {
                const QString tool = params.value(QStringLiteral("name")).toString();
                if (m_editsBlocked && !m_toolReadOnly.value(tool, false)) {
                    toClient(Mcp::response(id, Mcp::toolResult(
                        Mcp::toolError(QStringLiteral("instance_changed"),
                                       QStringLiteral("Now connected to a different GPU Cine Studio window: pid %1, "
                                                      "project \"%2\". Read the timeline first (any read tool, e.g. "
                                                      "get_status), then retry.")
                                           .arg(m_pinnedPid).arg(m_pinnedProject),
                                       QJsonObject{{QStringLiteral("pid"), double(m_pinnedPid)},
                                                   {QStringLiteral("projectName"), m_pinnedProject}}),
                        true, m_clientVersion)));
                    return;
                }
                m_inflight.insert(Mcp::idKey(id), InFlight{id, method, tool});
            } else if (isRequest && (id.isString() || id.isDouble())) {
                m_inflight.insert(Mcp::idKey(id), InFlight{id, method, QString()});
            }
            m_sock->write(line + '\n');
            m_sock->flush();
            if (!o.contains(QStringLiteral("id")) && method == QLatin1String("notifications/initialized"))
                fetchTools(false);
            return;
        }

        // ---- detached: answer locally
        if (!isRequest) return;   // notifications / stray responses are dropped
        if (!id.isString() && !id.isDouble()) {
            toClient(Mcp::errorResponse(QJsonValue::Null, -32600, QStringLiteral("invalid request: id must be a string or number")));
            return;
        }
        if (method == QLatin1String("initialize")) {
            toClient(Mcp::response(id, QJsonObject{
                {QStringLiteral("protocolVersion"), m_clientVersion},
                {QStringLiteral("capabilities"),
                 QJsonObject{{QStringLiteral("tools"), QJsonObject{{QStringLiteral("listChanged"), true}}}}},
                {QStringLiteral("serverInfo"), QJsonObject{{QStringLiteral("name"), QStringLiteral("gpu-cine-studio")},
                                                           {QStringLiteral("version"), m_version}}},
                {QStringLiteral("instructions"),
                 QStringLiteral("GPU Cine Studio video editor (MCP relay). No GPU Cine Studio window with AI control "
                                "is running right now: only get_status is available. When a window starts, the "
                                "tool list changes (notifications/tools/list_changed).")},
            }));
            return;
        }
        if (method == QLatin1String("ping")) {
            toClient(Mcp::response(id, {}));
            return;
        }
        if (!m_clientInitSeen) {
            toClient(Mcp::errorResponse(id, -32002, QStringLiteral("server not initialized: send initialize first")));
            return;
        }
        if (method == QLatin1String("tools/list")) {
            toClient(Mcp::response(id, QJsonObject{{QStringLiteral("tools"),
                                                    Mcp::shapeToolList(QJsonArray{Mcp::getStatusToolSpec()}, m_clientVersion)}}));
            return;
        }
        if (method == QLatin1String("tools/call")) {
            const QString tool = params.value(QStringLiteral("name")).toString();
            if (tool == QLatin1String("get_status")) {
                toClient(Mcp::response(id, Mcp::toolResult(detachedStatus(), false, m_clientVersion)));
            } else if (m_denied) {
                toClient(Mcp::response(id, Mcp::toolResult(
                    Mcp::toolError(QStringLiteral("connection_denied"), m_deniedMessage,
                                   QJsonObject{{QStringLiteral("pid"), double(m_deniedPid)}}),
                    true, m_clientVersion)));
            } else {
                toClient(Mcp::response(id, Mcp::toolResult(
                    Mcp::toolError(QStringLiteral("app_not_running"), notRunningMessage()), true, m_clientVersion)));
            }
            return;
        }
        toClient(Mcp::errorResponse(id, -32601, QStringLiteral("method not found: %1").arg(method)));
    }

    qint64 waitingForPid() const
    {
        if (m_fixedPid > 0) return m_fixedPid;
        if (m_pinnedPid > 0 && Mcp::isLiveInstance(m_pinnedPid, m_pinnedStartTime)) return m_pinnedPid;
        return 0;
    }

    QString notRunningMessage() const
    {
        const qint64 pid = waitingForPid();
        if (pid > 0) {
            if (Mcp::isLiveInstance(pid, m_fixedPid > 0 ? -1 : m_pinnedStartTime))
                return QStringLiteral("GPU Cine Studio (pid %1) has AI control switched off").arg(pid);
            return QStringLiteral("GPU Cine Studio (pid %1) is not running").arg(pid);
        }
        return QStringLiteral("No GPU Cine Studio window with AI control is running");
    }

    QJsonObject detachedStatus() const
    {
        QJsonArray running;
        for (const Mcp::InstanceInfo &i : Mcp::liveInstances(m_dir))
            running.append(QJsonObject{{QStringLiteral("pid"), double(i.pid)},
                                       {QStringLiteral("projectName"), i.projectName}});
        const qint64 pid = waitingForPid();
        const bool alive = pid > 0 && Mcp::isLiveInstance(pid, m_fixedPid > 0 ? -1 : m_pinnedStartTime);
        QJsonObject s{{QStringLiteral("appReachable"), false},
                      {QStringLiteral("reason"), m_denied ? QStringLiteral("connection_denied")
                                                 : alive ? QStringLiteral("ai_control_off") : QStringLiteral("not_running")},
                      {QStringLiteral("message"), m_denied ? m_deniedMessage : notRunningMessage()},
                      {QStringLiteral("runningInstances"), running},
                      {QStringLiteral("relay"), QJsonObject{{QStringLiteral("version"), m_version},
                                                            {QStringLiteral("runtimeDir"), m_dir}}}};
        if (m_fixedPid > 0) s.insert(QStringLiteral("pinnedPid"), double(m_fixedPid));
        else if (m_pinnedPid > 0) s.insert(QStringLiteral("pinnedPid"), double(m_pinnedPid));
        if (m_fixedPid > 0 && !running.isEmpty())
            s.insert(QStringLiteral("hint"), QStringLiteral("This client is fixed to pid %1 (--pid). Restart it without "
                                                            "--pid or with another pid to use a running window.").arg(m_fixedPid));
        return s;
    }

    QString m_dir;
    qint64 m_fixedPid = 0;
    QString m_socketOverride;
    QString m_version;

    QSocketNotifier *m_stdin = nullptr;
    QLocalSocket *m_sock = nullptr;
    QTimer m_retry;
    bool m_live = false;

    qint64 m_targetPid = 0;
    Mcp::InstanceInfo m_targetInfo;
    QList<Mcp::InstanceInfo> m_candidates;
    qint64 m_pinnedPid = 0;
    qint64 m_pinnedStartTime = -1;
    QString m_pinnedProject;
    bool m_editsBlocked = false;
    bool m_denied = false;
    qint64 m_deniedPid = 0;
    QHash<qint64, qint64> m_deniedInstances;   // pid -> start time: never asked again while it runs
    QString m_deniedMessage;

    QJsonObject m_clientInit;
    bool m_clientInitSeen = false;
    QString m_clientVersion = QStringLiteral("2025-06-18");
    bool m_notifyAfterTools = false;
    QHash<QString, InFlight> m_inflight;
    QHash<QString, bool> m_toolReadOnly;
    Mcp::LineReader m_inReader;
    Mcp::LineReader m_appReader{64 * 1024 * 1024};
};

void printHelp()
{
    fputs("Usage: gpu-cine-studio --mcp [--pid N] [--socket PATH]\n"
          "\n"
          "MCP stdio server for AI clients (Claude Code, opencode, Codex CLI, ...).\n"
          "Relays to the GPU Cine Studio window used most recently (with --pid N: to window N\n"
          "only). Example: claude mcp add --scope user gpu-cine-studio -- gpu-cine-studio --mcp\n"
          "\n"
          "Environment: GCS_MCP_RUNTIME_DIR overrides $XDG_RUNTIME_DIR/gpu-cine-studio.\n",
          stdout);
}

} // namespace

int McpRelay::run(int argc, char **argv, const char *appVersion)
{
    // A client that closed our stdout must not kill us with SIGPIPE mid-write.
    ::signal(SIGPIPE, SIG_IGN);
    qInstallMessageHandler(messageHandler);

    qint64 fixedPid = 0;
    QString socketOverride;
    for (int i = 2; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) { printHelp(); return 0; }
        if (!strcmp(a, "--version")) { printf("gpu-cine-studio %s (MCP relay)\n", appVersion); return 0; }
        if (!strcmp(a, "--pid") && i + 1 < argc) {
            bool ok = false;
            fixedPid = QByteArray(argv[++i]).toLongLong(&ok);
            if (!ok || fixedPid <= 0) { logLine(QStringLiteral("--pid needs a process id")); return 2; }
            continue;
        }
        if (!strcmp(a, "--socket") && i + 1 < argc) { socketOverride = QString::fromLocal8Bit(argv[++i]); continue; }
        logLine(QStringLiteral("unknown argument: %1 (see --mcp --help)").arg(QString::fromLocal8Bit(a)));
        return 2;
    }

    QCoreApplication app(argc, argv);
    QString dir = Mcp::runtimeDir();
    QString err;
    if (socketOverride.isEmpty() && QFileInfo::exists(dir) && !Mcp::checkRuntimeDir(dir, &err)) {
        // Never follow a runtime dir we do not own: answer as "not running".
        logLine(QStringLiteral("runtime dir refused: %1").arg(err));
        dir.clear();
    }
    Relay relay(dir, fixedPid, socketOverride, QString::fromLatin1(appVersion));
    return app.exec();
}
