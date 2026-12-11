// Unit tests for src/core/ai/McpSession (MCP phase 2, slice 1): protocol
// behaviour without sockets, against a fake ToolBackend.
#include <QtTest>

#include <QJsonArray>
#include <QJsonDocument>

#include "core/ai/McpCommon.h"
#include "core/ai/McpSession.h"

namespace {

class FakeBackend : public ToolBackend {
public:
    bool readOnly = false;
    bool async = false;
    QList<quint64> cancelled;
    QList<std::function<void()>> queued;
    CallContext lastCtx;

    QJsonArray toolList(bool readOnlyMode) const override
    {
        QJsonArray t{Mcp::getStatusToolSpec()};
        QJsonObject r = Mcp::getStatusToolSpec();
        r["name"] = "read_x";
        r["outputSchema"] = QJsonObject{{"type", "object"}};
        t.append(r);
        if (!readOnlyMode)
            t.append(QJsonObject{{"name", "edit_x"}, {"title", "Edit"}, {"description", "edit"},
                                 {"inputSchema", QJsonObject{{"type", "object"}}},
                                 {"annotations", QJsonObject{{"readOnlyHint", false}}}});
        return t;
    }
    bool hasTool(const QString &n) const override { return n == "get_status" || n == "read_x" || n == "edit_x"; }
    bool isReadOnlyTool(const QString &n) const override { return n != "edit_x"; }
    bool readOnlyMode() const override { return readOnly; }
    void callTool(quint64, const QString &name, const QJsonObject &args, const CallContext &ctx,
                  std::function<void(const QJsonObject &, const QJsonArray &)> done) override
    {
        lastCtx = ctx;
        QJsonObject result;
        if (args.value("fail").toBool())
            result = QJsonObject{{"ok", false}, {"error", QJsonObject{{"code", "not_found"}, {"message", "nope"}}}};
        else
            result = QJsonObject{{"ok", true}, {"tool", name}, {"args", args}};
        if (async) queued.append([done, result] { done(result, {}); });
        else done(result, {});
    }
    void cancelCall(quint64 id) override { cancelled.append(id); }
    QJsonObject instanceInfo() const override { return QJsonObject{{"pid", 42}}; }
    QString instructions() const override { return "inst"; }
    QString serverVersion() const override { return "1"; }
};

struct Harness {
    FakeBackend backend;
    McpSession session{&backend, "s1"};
    QList<QJsonObject> out;
    Harness() { QObject::connect(&session, &McpSession::send, [this](const QJsonObject &o) { out.append(o); }); }

    QJsonObject req(const QJsonValue &id, const QString &method, const QJsonObject &params = {})
    {
        out.clear();
        QJsonObject m{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}};
        if (!params.isEmpty()) m["params"] = params;
        session.handleLine(QJsonDocument(m).toJson(QJsonDocument::Compact));
        return out.isEmpty() ? QJsonObject() : out.last();
    }
    void notify(const QString &method, const QJsonObject &params = {})
    {
        out.clear();
        QJsonObject m{{"jsonrpc", "2.0"}, {"method", method}};
        if (!params.isEmpty()) m["params"] = params;
        session.handleLine(QJsonDocument(m).toJson(QJsonDocument::Compact));
    }
    QJsonObject init(const QString &version = "2025-06-18", const QString &name = "gcs-test")
    {
        QJsonObject r = req(1, "initialize", QJsonObject{{"protocolVersion", version},
                                                         {"clientInfo", QJsonObject{{"name", name}}},
                                                         {"capabilities", QJsonObject{}}});
        notify("notifications/initialized");
        return r;
    }
    static int errCode(const QJsonObject &r) { return r.value("error").toObject().value("code").toInt(); }
};

} // namespace

class TstMcpSession : public QObject {
    Q_OBJECT
private slots:
    void initGating()
    {
        Harness h;
        QCOMPARE(Harness::errCode(h.req(1, "tools/list")), -32002);
        QCOMPARE(Harness::errCode(h.req(2, "tools/call", QJsonObject{{"name", "get_status"}})), -32002);
        QJsonObject r = h.req(3, "ping");
        QVERIFY(r.contains("result"));
        QSignalSpy spy(&h.session, &McpSession::initialized);
        r = h.init("2025-06-18", "  my\nclient ");
        QCOMPARE(r.value("result").toObject().value("protocolVersion").toString(), QStringLiteral("2025-06-18"));
        QCOMPARE(r.value("result").toObject().value("instructions").toString(), QStringLiteral("inst"));
        QVERIFY(r.value("result").toObject().value("capabilities").toObject().value("tools").toObject().value("listChanged").toBool());
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toString(), QStringLiteral("my client"));
        QCOMPARE(h.session.clientName(), QStringLiteral("my client"));
        QCOMPARE(Harness::errCode(h.req(4, "initialize", QJsonObject{{"protocolVersion", "2025-06-18"}})), -32600);
    }

    void malformed()
    {
        Harness h;
        h.init();
        h.out.clear();
        h.session.handleLine("{not json");
        QCOMPARE(Harness::errCode(h.out.last()), -32700);
        QVERIFY(h.out.last().value("id").isNull());
        h.session.handleLine("[{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}]");
        QCOMPARE(Harness::errCode(h.out.last()), -32600);
        h.session.handleLine("42");   // Qt 6.4 rejects top-level scalars as a parse error
        QVERIFY(Harness::errCode(h.out.last()) == -32600 || Harness::errCode(h.out.last()) == -32700);
        h.session.handleLine("{\"jsonrpc\":\"2.0\",\"id\":null,\"method\":\"ping\"}");
        QCOMPARE(Harness::errCode(h.out.last()), -32600);
        QCOMPARE(Harness::errCode(h.req(9, "resources/list")), -32601);
        QCOMPARE(Harness::errCode(h.req(10, "tools/call", QJsonObject{{"name", "nope"}})), -32602);
        QCOMPARE(Harness::errCode(h.req(11, "tools/call")), -32602);
        // A response from the client is ignored silently.
        h.out.clear();
        h.session.handleLine("{\"jsonrpc\":\"2.0\",\"id\":5,\"result\":{}}");
        QVERIFY(h.out.isEmpty());
        // id types: string ids work and are echoed as strings.
        QCOMPARE(h.req("abc", "ping").value("id").toString(), QStringLiteral("abc"));
    }

    void versionShaping_data()
    {
        QTest::addColumn<QString>("requested");
        QTest::addColumn<QString>("negotiated");
        QTest::addColumn<bool>("structured");
        QTest::newRow("2025-11-25") << "2025-11-25" << "2025-11-25" << true;
        QTest::newRow("2025-06-18") << "2025-06-18" << "2025-06-18" << true;
        QTest::newRow("2025-03-26") << "2025-03-26" << "2025-03-26" << false;
        QTest::newRow("unknown") << "2099-01-01" << "2025-06-18" << true;
    }
    void versionShaping()
    {
        QFETCH(QString, requested);
        QFETCH(QString, negotiated);
        QFETCH(bool, structured);
        Harness h;
        QCOMPARE(h.init(requested).value("result").toObject().value("protocolVersion").toString(), negotiated);
        const QJsonArray tools = h.req(2, "tools/list").value("result").toObject().value("tools").toArray();
        QCOMPARE(tools.size(), 3);
        bool sawTitle = false, sawOutput = false;
        for (const QJsonValue &t : tools) {
            sawTitle |= t.toObject().contains("title");
            sawOutput |= t.toObject().contains("outputSchema");
        }
        QCOMPARE(sawTitle, structured);
        QCOMPARE(sawOutput, structured);
        QJsonObject r = h.req(3, "tools/call", QJsonObject{{"name", "read_x"}, {"arguments", QJsonObject{{"a", 1}}}})
                            .value("result").toObject();
        QCOMPARE(r.value("isError").toBool(), false);
        QCOMPARE(r.contains("structuredContent"), structured);
        const QJsonObject text = QJsonDocument::fromJson(
            r.value("content").toArray().at(0).toObject().value("text").toString().toUtf8()).object();
        QCOMPARE(text.value("tool").toString(), QStringLiteral("read_x"));
        QCOMPARE(text.value("instance").toObject().value("pid").toInt(), 42);
        if (structured) QCOMPARE(r.value("structuredContent").toObject(), text);
        // Errors never carry structuredContent.
        r = h.req(4, "tools/call", QJsonObject{{"name", "read_x"}, {"arguments", QJsonObject{{"fail", true}}}})
                .value("result").toObject();
        QVERIFY(r.value("isError").toBool());
        QVERIFY(!r.contains("structuredContent"));
        const QJsonObject err = QJsonDocument::fromJson(
            r.value("content").toArray().at(0).toObject().value("text").toString().toUtf8()).object();
        QCOMPARE(err.value("error").toObject().value("code").toString(), QStringLiteral("not_found"));
        QCOMPARE(err.value("instance").toObject().value("pid").toInt(), 42);
    }

    void aiContext()
    {
        Harness h;
        h.init("2025-06-18", "claude-code");
        h.req(2, "tools/call", QJsonObject{{"name", "edit_x"}});
        QCOMPARE(h.backend.lastCtx.source, QStringLiteral("ai"));
        QCOMPARE(h.backend.lastCtx.clientName, QStringLiteral("claude-code"));
        QCOMPARE(h.backend.lastCtx.sessionId, QStringLiteral("s1"));
    }

    void badArguments()
    {
        Harness h;
        h.init();
        QJsonObject m{{"jsonrpc", "2.0"}, {"id", 5}, {"method", "tools/call"},
                      {"params", QJsonObject{{"name", "read_x"}, {"arguments", QJsonArray{1}}}}};
        h.out.clear();
        h.session.handleMessage(m);
        QVERIFY(h.out.last().value("result").toObject().value("isError").toBool());
    }

    void readOnlyMode()
    {
        Harness h;
        h.backend.readOnly = true;
        h.init();
        const QJsonArray tools = h.req(2, "tools/list").value("result").toObject().value("tools").toArray();
        QCOMPARE(tools.size(), 2);
        const QJsonObject r = h.req(3, "tools/call", QJsonObject{{"name", "edit_x"}}).value("result").toObject();
        QVERIFY(r.value("isError").toBool());
        QVERIFY(r.value("content").toArray().at(0).toObject().value("text").toString().contains("\"denied\""));
        QVERIFY(h.backend.lastCtx.clientName.isEmpty());   // never reached the backend
        // list_changed after a toggle
        h.out.clear();
        h.session.notifyToolsChanged();
        QCOMPARE(h.out.last().value("method").toString(), QStringLiteral("notifications/tools/list_changed"));
    }

    void cancelWhileRunning()
    {
        Harness h;
        h.backend.async = true;
        h.init();
        h.req(7, "tools/call", QJsonObject{{"name", "read_x"}});
        QVERIFY(h.out.isEmpty());
        QCOMPARE(h.session.pendingCalls(), 1);
        h.notify("notifications/cancelled", QJsonObject{{"requestId", 7}, {"reason", "user"}});
        QCOMPARE(h.backend.cancelled.size(), 1);
        h.out.clear();
        h.backend.queued.takeFirst()();
        QVERIFY(h.out.isEmpty());                 // no response for a cancelled call
        QCOMPARE(h.session.pendingCalls(), 0);
        // Cancelling an unknown / finished id is ignored; the next call works.
        h.notify("notifications/cancelled", QJsonObject{{"requestId", 7}});
        h.req(8, "tools/call", QJsonObject{{"name", "read_x"}});
        h.backend.queued.takeFirst()();
        QCOMPARE(h.out.last().value("id").toInt(), 8);
        QVERIFY(h.out.last().contains("result"));
    }

    void cancelBeforeRunning()
    {
        // Two queued calls; the second is cancelled before the first finished
        // (i.e. before it could run) - only the first is answered.
        Harness h;
        h.backend.async = true;
        h.init();
        h.req(1, "tools/call", QJsonObject{{"name", "read_x"}});
        h.req(2, "tools/call", QJsonObject{{"name", "read_x"}});
        h.notify("notifications/cancelled", QJsonObject{{"requestId", 2}});
        h.out.clear();
        h.backend.queued.takeFirst()();
        h.backend.queued.takeFirst()();
        QCOMPARE(h.out.size(), 1);
        QCOMPARE(h.out.first().value("id").toInt(), 1);
    }

    void duplicateId()
    {
        Harness h;
        h.backend.async = true;
        h.init();
        h.req(3, "tools/call", QJsonObject{{"name", "read_x"}});
        QCOMPARE(Harness::errCode(h.req(3, "tools/call", QJsonObject{{"name", "read_x"}})), -32600);
    }

    void approvalPending()
    {
        Harness h;
        h.init();
        h.session.setApprovalPending();
        QVERIFY(!h.session.isApproved());
        const QJsonArray tools = h.req(2, "tools/list").value("result").toObject().value("tools").toArray();
        QCOMPARE(tools.size(), 1);
        QCOMPARE(tools.at(0).toObject().value("name").toString(), QStringLiteral("get_status"));
        QJsonObject r = h.req(3, "tools/call", QJsonObject{{"name", "read_x"}}).value("result").toObject();
        QVERIFY(r.value("isError").toBool());
        const QJsonObject err = QJsonDocument::fromJson(
            r.value("content").toArray().at(0).toObject().value("text").toString().toUtf8()).object();
        QCOMPARE(err.value("error").toObject().value("code").toString(), QStringLiteral("approval_pending"));
        QVERIFY(h.backend.lastCtx.clientName.isEmpty());   // never reached the backend
        // get_status passes, flagged as pending
        h.req(4, "tools/call", QJsonObject{{"name", "get_status"}});
        QVERIFY(h.backend.lastCtx.approvalPending);
        // approve -> list_changed, full list
        h.out.clear();
        h.session.approve();
        QCOMPARE(h.out.size(), 1);
        QCOMPARE(h.out.first().value("method").toString(), QStringLiteral("notifications/tools/list_changed"));
        QVERIFY(h.session.isApproved());
        QCOMPARE(h.req(5, "tools/list").value("result").toObject().value("tools").toArray().size(), 3);
        h.req(6, "tools/call", QJsonObject{{"name", "edit_x"}});
        QVERIFY(!h.backend.lastCtx.approvalPending);
    }

    void approvalDenied()
    {
        Harness h;
        h.init();
        h.session.setApprovalPending();
        QSignalSpy close(&h.session, &McpSession::closeRequested);
        h.out.clear();
        h.session.deny("denied!");
        QCOMPARE(close.count(), 1);
        QCOMPARE(h.out.size(), 1);
        QVERIFY(h.out.first().value("id").isNull());
        QCOMPARE(h.out.first().value("error").toObject().value("data").toObject().value("code").toString(),
                 QStringLiteral("connection_denied"));
        QCOMPARE(Harness::errCode(h.req(7, "tools/list")), -32000);
        h.out.clear();
        h.session.notifyToolsChanged();
        QVERIFY(h.out.isEmpty());
    }

    void sessionDestroyedWhileRunning()
    {
        auto *backend = new FakeBackend;
        backend->async = true;
        {
            McpSession s(backend, "s9");
            s.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}})");
            s.handleLine(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"read_x"}})");
        }
        QCOMPARE(backend->cancelled.size(), 1);
        backend->queued.takeFirst()();   // must not crash
        delete backend;
    }
};

QTEST_GUILESS_MAIN(TstMcpSession)
#include "tst_mcpsession.moc"
