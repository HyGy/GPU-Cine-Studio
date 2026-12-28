#include "TestApiServer.h"
#include "ai/ToolRegistry.h"

#include <QQmlApplicationEngine>
#include <QQmlExpression>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QLocalServer>
#include <QLocalSocket>
#include <QJsonDocument>
#include <QJsonArray>
#include <QStandardPaths>
#include <QAbstractEventDispatcher>
#include <QCoreApplication>
#include <QCursor>
#include <QGuiApplication>
#include <QDebug>
#include <QDir>
#include <QTimer>
#include <QPointer>
#include <QPointingDevice>
#include <QWheelEvent>

TestApiServer::TestApiServer(QQmlApplicationEngine *engine, QObject *rootObject,
                              const QString &socketPath, QObject *parent)
    : QObject(parent), m_engine(engine), m_root(rootObject), m_server(nullptr)
{
    m_socketPath = socketPath;
    if (m_socketPath.isEmpty()) {
        QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (runtimeDir.isEmpty()) runtimeDir = QDir::tempPath();
        m_socketPath = runtimeDir + QString("/gpu-cine-studio-%1.sock").arg(QCoreApplication::applicationPid());
    }
}

TestApiServer::~TestApiServer()
{
    if (m_server) {
        m_server->close();
        QLocalServer::removeServer(m_socketPath);
    }
}

bool TestApiServer::listen()
{
    // Stale socket file from a previous crash (the SIGSEGV handler
    // re-raises the signal - destructors never run) - removeServer()
    // clears it before we try to bind, exactly as QLocalServer's own docs
    // recommend for this situation.
    QLocalServer::removeServer(m_socketPath);

    m_server = new QLocalServer(this);
    // User-only access on the socket FILE is the actual access control
    // here (this is a Unix domain socket, not TCP - nothing to firewall,
    // nothing reachable off this host at all).
    m_server->setSocketOptions(QLocalServer::UserAccessOption);

    if (!m_server->listen(m_socketPath)) {
        qWarning() << "TestApiServer: failed to listen on" << m_socketPath
                   << ":" << m_server->errorString();
        return false;
    }

    connect(m_server, &QLocalServer::newConnection, this, &TestApiServer::onNewConnection);
    // The app has just handled everything it had to do: the moment a condition can have changed.
    connect(QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock,
            this, &TestApiServer::checkWaiters);
    // Only a fallback for state changed by another thread without waking this one, and settle's clock.
    m_waitTimer.setTimerType(Qt::PreciseTimer);
    m_waitTimer.setInterval(8);
    connect(&m_waitTimer, &QTimer::timeout, this, &TestApiServer::checkWaiters);
    qInfo() << "TestApiServer: listening on" << m_socketPath;
    return true;
}

void TestApiServer::onNewConnection()
{
    while (QLocalSocket *sock = m_server->nextPendingConnection()) {
        m_buffers.insert(sock, QByteArray());
        connect(sock, &QLocalSocket::readyRead, this, &TestApiServer::onReadyRead);
        connect(sock, &QLocalSocket::disconnected, this, &TestApiServer::onDisconnected);
    }
}

void TestApiServer::onDisconnected()
{
    QLocalSocket *sock = qobject_cast<QLocalSocket *>(sender());
    if (!sock) return;
    m_buffers.remove(sock);
    m_slots.remove(sock);
    sock->deleteLater();
}

void TestApiServer::onReadyRead()
{
    QLocalSocket *sock = qobject_cast<QLocalSocket *>(sender());
    if (!sock) return;

    QByteArray &buf = m_buffers[sock];
    buf.append(sock->readAll());

    // Guard against a runaway/misbehaving client filling memory with a
    // line that never terminates.
    if (buf.size() > 1024 * 1024) {
        qWarning() << "TestApiServer: client line exceeded 1MiB, dropping connection";
        sock->disconnectFromServer();
        return;
    }

    int nl;
    while ((nl = buf.indexOf('\n')) >= 0) {
        QByteArray line = buf.left(nl);
        buf.remove(0, nl + 1);

        if (line.trimmed().isEmpty()) continue;

        QJsonParseError perr;
        QJsonDocument doc = QJsonDocument::fromJson(line, &perr);
        auto slot = std::make_shared<Slot>();
        m_slots[sock].append(slot);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
            slot->response["ok"] = false;
            slot->response["error"] = QString("invalid JSON: %1").arg(perr.errorString());
            slot->ready = true;
        } else {
            QJsonObject req = doc.object();
            if (req.value("cmd").toString() == "tool" && m_tools) {
                dispatchTool(req, slot, sock);
            } else if (req.value("cmd").toString() == "waitFor" || req.value("cmd").toString() == "settle") {
                startWaiter(req, slot, sock);
            } else {
                slot->response = dispatch(req);
                if (req.contains("id")) slot->response["id"] = req.value("id");
                slot->ready = true;
            }
        }
    }
    flush(sock);
}

void TestApiServer::flush(QLocalSocket *sock)
{
    auto it = m_slots.find(sock);
    if (it == m_slots.end()) return;
    bool wrote = false;
    while (!it->isEmpty() && it->first()->ready) {
        sock->write(QJsonDocument(it->first()->response).toJson(QJsonDocument::Compact));
        sock->write("\n");
        it->removeFirst();
        wrote = true;
    }
    if (wrote) sock->flush();
}

// {"cmd":"tool","name":"delete_clips","arguments":{...}[,"source":"ai","client":"x"]}
// -> the tool's JSON result (its own ok/error). source defaults to "user"
// (the test drives the app as the user would); "ai" makes the undo step
// "AI: <label>" exactly like an MCP call. Goes through the registry's
// queue like an MCP call (not the AI pause gate: no MCP session).
void TestApiServer::dispatchTool(const QJsonObject &req, std::shared_ptr<Slot> slot, QLocalSocket *sock)
{
    CallContext ctx;
    ctx.source = req.value("source").toString() == "ai" ? "ai" : "user";
    ctx.clientName = req.value("client").toString();
    const QJsonValue id = req.value("id");
    QPointer<QLocalSocket> s(sock);
    QPointer<TestApiServer> self(this);
    m_tools->call(req.value("name").toString(), req.value("arguments").toObject(), ctx,
                  [self, s, slot, id](const QJsonObject &result) {
        // Images (preview_frame "_content") do not go over the test socket:
        // the MCP transport tests cover them; here only their count.
        QJsonObject r = result;
        if (r.contains("_content")) {
            r["imageCount"] = r.value("_content").toArray().size();
            r.remove("_content");
        }
        slot->response = QJsonObject{{"ok", true}, {"result", r}};
        if (!id.isUndefined()) slot->response["id"] = id;
        slot->ready = true;
        if (self && s) self->flush(s);
    });
}

// A running one-shot QML Timer, as "timer <ms> in <owner type>"; "" = none.
QString TestApiServer::pendingTimer() const
{
    // objects declared in QML hang on their QObject parent, delegates and Loader content on the visual one
    QList<QObject *> todo{m_root};
    for (QObject *w : m_watched) todo.append(w);
    QSet<QObject *> seen;
    while (!todo.isEmpty()) {
        QObject *o = todo.takeLast();
        if (seen.contains(o)) continue;
        seen.insert(o);
        todo.append(o->children());
        if (auto *item = qobject_cast<QQuickItem *>(o))
            for (QQuickItem *c : item->childItems()) todo.append(c);
        if (auto *win = qobject_cast<QQuickWindow *>(o)) todo.append(win->contentItem());
        if (qstrcmp(o->metaObject()->className(), "QQmlTimer") != 0) continue;
        if (!o->property("running").toBool() || o->property("repeat").toBool()) continue;
        const int ms = o->property("interval").toInt();
        if (ms <= 1500)
            return QString("timer %1 ms in %2").arg(ms).arg(o->parent() ? o->parent()->metaObject()->className() : "?");
    }
    return QString();
}

void TestApiServer::watchFrames()
{
    for (QWindow *w : QGuiApplication::topLevelWindows()) {
        auto *q = qobject_cast<QQuickWindow *>(w);
        if (!q || m_watched.contains(q)) continue;
        m_watched.insert(q);
        // frameSwapped comes from the render thread: queued to this one
        connect(q, &QQuickWindow::frameSwapped, this, [this] { ++m_frames; }, Qt::QueuedConnection);
        connect(q, &QObject::destroyed, this, [this](QObject *o) { m_watched.remove(o); });
    }
}

// {"cmd":"waitFor","expr":"...","timeoutMs":30000} -> the expression's value as soon as it is true.
// {"cmd":"settle"[,"restMs":34][,"expr":"quiet condition"][,"delayed":true][,"timeoutMs":3000]}
//   -> {"ms", "rest", "busy"}: all input sent so far (xdotool) is handled, expr is true and no window
//   has shown a new frame for restMs. rest:false = still busy (with what) when the time was up.
void TestApiServer::startWaiter(const QJsonObject &req, std::shared_ptr<Slot> slot, QLocalSocket *sock)
{
    auto w = std::make_shared<Waiter>();
    w->sock = sock;
    w->slot = slot;
    w->id = req.value("id");
    w->expr = req.value("expr").toString();
    w->settle = req.value("cmd").toString() == "settle";
    w->delayed = req.value("delayed").toBool();
    w->restMs = req.value("restMs").toInt(34);          // two frames at 60 Hz
    w->deadline = QDeadlineTimer(req.value("timeoutMs").toInt(w->settle ? 3000 : 30000));
    w->started.start();
    w->sinceActivity.start();
    watchFrames();
    w->frames = m_frames;
    // Input barrier: a round trip to the X server. Every event it sent before (the xdotool call is
    // over) is in Qt's queue once this returns, so the event loop handles it before the rest counts.
    if (w->settle) QCursor::pos();
    m_waiters.append(w);
    if (!m_waitTimer.isActive()) m_waitTimer.start();
}

void TestApiServer::checkWaiters()
{
    if (m_waiters.isEmpty() || m_checking) return;
    m_checking = true;
    const auto waiters = m_waiters;
    for (const auto &w : waiters) {
        bool done = !w->sock;
        QJsonValue v;
        QString err;
        if (!done && !w->expr.isEmpty()) v = evaluate(w->expr, &err);
        const bool truthy = v.isBool() ? v.toBool() : v.isDouble() ? v.toDouble() != 0
                          : v.isString() ? !v.toString().isEmpty() : (v.isObject() || v.isArray());
        QJsonObject res;
        if (done) {
        } else if (!err.isEmpty() && w->settle) {
            res = {{"ok", false}, {"error", err}};
            done = true;
        } else if (w->settle) {
            watchFrames();                              // a window opened meanwhile
            if (m_frames != w->frames) { w->frames = m_frames; w->busy = "frames"; w->sinceActivity.restart(); }
            if (!w->expr.isEmpty() && !truthy) { w->busy = "expr"; w->sinceActivity.restart(); }
            bool rest = w->sinceActivity.elapsed() >= w->restMs;
            // asked for the delayed steps too (a one-shot QML Timer: debounced save, late refresh, wheel burst)
            const QString timer = rest && w->delayed ? pendingTimer() : QString();
            if (!timer.isEmpty()) { rest = false; w->busy = timer; w->sinceActivity.restart(); }
            if (rest || w->deadline.hasExpired()) {
                res = {{"ok", true}, {"result", QJsonObject{{"ms", w->started.elapsed()}, {"rest", rest},
                                                            {"busy", w->busy}}}};
                done = true;
            }
        } else if (err.isEmpty() && truthy) {
            res = {{"ok", true}, {"result", v}};
            done = true;
        } else if (w->deadline.hasExpired()) {
            res = {{"ok", false}, {"error", err.isEmpty()
                ? QString("waitFor timed out: %1 (last value %2)").arg(w->expr,
                      QString::fromUtf8(QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact)))
                : err}};
            done = true;
        }
        if (!done) continue;
        m_waiters.removeOne(w);
        if (!w->sock) continue;
        if (!w->id.isUndefined()) res["id"] = w->id;
        w->slot->response = res;
        w->slot->ready = true;
        flush(w->sock);
    }
    if (m_waiters.isEmpty()) m_waitTimer.stop();
    m_checking = false;
}

QJsonValue TestApiServer::evaluate(const QString &expr, QString *errorOut)
{
    // QQmlExpression::evaluate()'s QVariant result only round-trips
    // plain scalar types through QJsonValue::fromVariant() - a JS object
    // or array literal comes back as an opaque QVariant that
    // fromVariant() silently turns into null, indistinguishable from a
    // real null/undefined result. Routing the result through the QML
    // engine's own JSON.stringify() sidesteps that entirely: whatever
    // comes back is always a plain QString of JSON text. Wrapped in a
    // single-element array so a top-level scalar (e.g. "eval: 1+1") is
    // still valid JSON on its own (a bare top-level scalar is only valid
    // per newer JSON specs, not guaranteed across Qt JSON parser
    // versions). __v is assigned exactly once, so this is still exactly
    // one evaluation of `expr` - no double side effects for exec().
    QString wrapped = QStringLiteral(
        "(function(){ var __v = (%1); return JSON.stringify([__v === undefined ? null : __v]); })()"
    ).arg(expr);

    QQmlExpression qexpr(qmlContext(m_root), m_root, wrapped);
    QVariant result = qexpr.evaluate();
    if (qexpr.hasError()) {
        if (errorOut) *errorOut = qexpr.error().toString();
        return QJsonValue();
    }

    if (!result.canConvert<QString>()) {
        if (errorOut) *errorOut = "internal error: JSON.stringify did not return a string";
        return QJsonValue();
    }

    QJsonParseError perr;
    QJsonDocument doc = QJsonDocument::fromJson(result.toString().toUtf8(), &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isArray() || doc.array().size() != 1) {
        if (errorOut) *errorOut = QString("internal error: could not parse stringified result: %1").arg(perr.errorString());
        return QJsonValue();
    }
    return doc.array().at(0);
}

QJsonObject TestApiServer::cmdState()
{
    QString err;
    QJsonValue v = evaluate(QStringLiteral(
        "({"
        "currentWorkspace: root.currentWorkspace,"
        "isProjectOpen: root.isProjectOpen,"
        "projectName: Backend.getSetting('project/name',''),"
        "projectLocation: Backend.getSetting('project/location',''),"
        "editingLoaded: !!(editingWorkspaceLoader && editingWorkspaceLoader.item),"
        "clipCount: (root.timelinePanelRef ? root.timelinePanelRef.clipsModel.count : -1),"
        "playing: (editingWorkspaceLoader && editingWorkspaceLoader.item && editingWorkspaceLoader.item.timelineEngine) ? editingWorkspaceLoader.item.timelineEngine.playing : false,"
        "position: (editingWorkspaceLoader && editingWorkspaceLoader.item && editingWorkspaceLoader.item.timelineEngine) ? editingWorkspaceLoader.item.timelineEngine.position : 0,"
        "totalDuration: (editingWorkspaceLoader && editingWorkspaceLoader.item && editingWorkspaceLoader.item.timelineEngine) ? editingWorkspaceLoader.item.timelineEngine.totalDuration : 0"
        "})"), &err);

    QJsonObject out;
    if (!err.isEmpty()) {
        out["__error__"] = err;
        return out;
    }
    return v.toObject();
}

QJsonObject TestApiServer::cmdScreenshot(const QString &path, QString *errorOut)
{
    QQuickWindow *win = qobject_cast<QQuickWindow *>(m_root);
    QJsonObject out;
    if (!win) {
        if (errorOut) *errorOut = "root object is not a QQuickWindow";
        return out;
    }
    QImage img = win->grabWindow();
    if (img.isNull()) {
        if (errorOut) *errorOut = "grabWindow() returned a null image";
        return out;
    }
    if (!img.save(path)) {
        if (errorOut) *errorOut = QString("failed to save image to %1").arg(path);
        return out;
    }
    out["path"] = path;
    out["w"] = img.width();
    out["h"] = img.height();
    return out;
}

QJsonObject TestApiServer::dispatch(const QJsonObject &req)
{
    QJsonObject res;
    const QString cmd = req.value("cmd").toString();

    if (cmd == "ping") {
        QJsonObject result;
        result["app"] = "gpu-cine-studio";
        result["api"] = 1;
        result["pid"] = QCoreApplication::applicationPid();
        res["ok"] = true;
        res["result"] = result;
        return res;
    }

    if (cmd == "eval" || cmd == "exec") {
        QString src = req.value(cmd == "eval" ? "expr" : "src").toString();
        if (cmd == "exec") src = "(function(){\n" + src + "\n})()";
        QString err;
        QJsonValue v = evaluate(src, &err);
        if (!err.isEmpty()) {
            res["ok"] = false;
            res["error"] = err;
        } else {
            res["ok"] = true;
            res["result"] = v;
        }
        return res;
    }

    if (cmd == "state") {
        QJsonObject s = cmdState();
        if (s.contains("__error__")) {
            res["ok"] = false;
            res["error"] = s.value("__error__");
        } else {
            res["ok"] = true;
            res["result"] = s;
        }
        return res;
    }

    if (cmd == "screenshot") {
        QString err;
        QJsonObject r = cmdScreenshot(req.value("path").toString(), &err);
        if (!err.isEmpty()) {
            res["ok"] = false;
            res["error"] = err;
        } else {
            res["ok"] = true;
            res["result"] = r;
        }
        return res;
    }

    // {"cmd":"tool","name":"delete_clips","arguments":{...}[,"source":"ai","client":"x"]}
    // -> the tool's JSON result (its own ok/error). source defaults to
    // "user" (the test drives the app as the user would); "ai" makes the
    // undo step "AI: <label>" exactly like an MCP call.
    if (cmd == "tool" || cmd == "tools") {
        if (!m_tools) {
            res["ok"] = false;
            res["error"] = "tool registry not available";
            return res;
        }
        res["ok"] = true;
        if (cmd == "tools") {
            res["result"] = m_tools->list();
            return res;
        }
        CallContext ctx;
        ctx.source = req.value("source").toString() == "ai" ? "ai" : "user";
        ctx.clientName = req.value("client").toString();
        res["result"] = m_tools->callSync(req.value("name").toString(), req.value("arguments").toObject(), ctx);
        return res;
    }

    // two fingers on a touchpad at a point of the screen, in small amounts like a real one
    // (no X server for tests has a touchpad)
    if (cmd == "touchpad") {
        auto *win = qobject_cast<QQuickWindow *>(m_root);
        static QPointingDevice pad(QStringLiteral("test touchpad"), 0x7463, QInputDevice::DeviceType::TouchPad, QPointingDevice::PointerType::Finger,
                                   QInputDevice::Capability::Position | QInputDevice::Capability::Scroll, 1, 3);
        const QPointF global(req.value("x").toDouble(), req.value("y").toDouble());
        const QPoint one(req.value("dx").toInt(), req.value("dy").toInt());
        const auto mods = req.value("ctrl").toBool() ? Qt::ControlModifier : Qt::NoModifier;
        for (int i = 0; win && i < req.value("n").toInt(1); ++i) {
            QWheelEvent ev(win->mapFromGlobal(global), global, QPoint(), one, Qt::NoButton, mods, Qt::NoScrollPhase, false, Qt::MouseEventNotSynthesized, &pad);
            QCoreApplication::sendEvent(win, &ev);
        }
        res["ok"] = win != nullptr;
        res["result"] = true;
        return res;
    }

    if (cmd == "quit") {
        res["ok"] = true;
        res["result"] = QJsonObject{{"quitting", true}};
        QTimer::singleShot(0, qApp, &QCoreApplication::quit);
        return res;
    }

    res["ok"] = false;
    res["error"] = QString("unknown command: %1").arg(cmd);
    return res;
}
