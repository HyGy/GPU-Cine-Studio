#ifndef TOOLREGISTRY_H
#define TOOLREGISTRY_H

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>

#include "ToolCall.h"
#include "core/edit/EditCommands.h"

class QTimer;
class FrameGrabber;
class StillGallery;

// Tool names + JSON arguments -> EditCommands / read handlers (MCP plan 2.6,
// ToolRegistry v2). Used by the MCP sessions (AiControl), TestApiServer's
// "tool" command and, later, the in-app assistant. Knows nothing about MCP
// framing or sockets.
//
// - Every tool's spec (name, title, description, inputSchema, outputSchema,
//   annotations) is a schema file :/ai/schemas/<tool>.json - the single
//   source of truth. Arguments are validated against the inputSchema
//   (SchemaCheck: unknown keys, types, enum, min/max) before a handler runs;
//   handlers only check what a schema cannot express ("exactly one of").
// - Times: seconds (*_s), a timecode string "HH:MM:SS:FF" at the PROJECT
//   frame rate (*_tc) or a frame number (*_frame); exactly one form per
//   time. Snapped to the project frame grid (frame = round(s * fps));
//   results echo seconds, timecode, frame and fps.
// - Read tools run at once. Edit tools (Mode::Exclusive) run one at a time
//   in arrival order (FIFO); a slow (async) one holds the queue until it
//   finishes or times out. The gate (AiControl: AI pause) is checked when a
//   call STARTS, so a call still queued when the user pauses is refused.
// - Results use the EditCommands convention: {ok:true, ...} or
//   {ok:false, error:{code, message[, details]}}.
class ToolRegistry : public QObject {
    Q_OBJECT
public:
    explicit ToolRegistry(EditCommands *edit, QObject *parent = nullptr);
    ~ToolRegistry() override;

    enum class Mode { Read, Exclusive };
    using Done = std::function<void(const QJsonObject &result)>;
    using SyncHandler = std::function<QJsonObject(const QJsonObject &args, const CallContext &ctx)>;
    using AsyncHandler = std::function<void(const QJsonObject &args, const CallContext &ctx, Done done)>;
    using ReadHandler = std::function<QJsonObject(const QJsonObject &args)>;
    // An error result refuses the call (checked when it starts); {} lets it run.
    using Gate = std::function<QJsonObject(const QString &tool, const CallContext &ctx)>;

    // spec: the schema file's object. readOnlyHint (annotations) decides
    // read-only mode visibility; Mode::Read tools are forced readOnlyHint.
    void registerTool(const QJsonObject &spec, Mode mode, SyncHandler handler);
    void registerAsyncTool(const QJsonObject &spec, Mode mode, AsyncHandler handler, int timeoutMs = 15000);
    // A read-only tool implemented elsewhere (TimelineQueries, get_status).
    void registerReadTool(const QJsonObject &spec, ReadHandler handler);

    void setGate(Gate gate) { m_gate = std::move(gate); }
    void setGallery(StillGallery *g);    // the *_still tools

    // Asynchronous call: `done` runs exactly once (possibly before this
    // returns), unless the call is cancelled while still queued - then it
    // runs with error "cancelled". callId 0 = assign one. Returns the id.
    quint64 call(const QString &name, const QJsonObject &args, const CallContext &ctx, Done done,
                 quint64 callId = 0);
    // A queued (not yet started) call is dropped; a running one is told through
    // CallContext::cancelled (long running tools stop, the others finish).
    void cancel(quint64 callId);
    // Synchronous convenience for sync tools (no queue wait: refused with
    // "busy" when an async edit is running). Async tools -> error.
    QJsonObject callSync(const QString &name, const QJsonObject &args, const CallContext &ctx);

    // [{name, title, description, inputSchema, outputSchema, annotations}]
    // newest-protocol form; readOnlyMode hides tools with readOnlyHint false.
    QJsonArray list(bool readOnlyMode = false) const;
    bool has(const QString &name) const { return m_tools.contains(name); }
    bool isReadOnly(const QString &name) const;
    // preview_frame is moving the playhead right now (get_status).
    bool previewProbeActive() const;
    int queueLength() const { return int(m_queue.size()) + (m_running ? 1 : 0); }

    // :/ai/schemas/<name>.json ({} + a warning when missing / invalid).
    static QJsonObject loadSpec(const QString &name);
    // The project frame rate tools use for frames/timecodes.
    static double projectFps();

private:
    struct Tool {
        QJsonObject spec;
        Mode mode = Mode::Read;
        SyncHandler sync;
        AsyncHandler async;
        int timeoutMs = 15000;
    };
    struct Pending {
        quint64 id = 0;
        QString name;
        QJsonObject args;
        CallContext ctx;
        Done done;
    };
    void addTool(const QString &name, Tool t);
    void registerEditTools();
    void registerGalleryTools();
    void start(const Pending &p);
    void pump();
    QJsonObject validate(const Tool &t, const QJsonObject &args) const;

    QPointer<EditCommands> m_edit;
    QPointer<StillGallery> m_gallery;
    QHash<QString, Tool> m_tools;
    QStringList m_order;
    Gate m_gate;
    QList<Pending> m_queue;
    bool m_running = false;
    bool m_pumpQueued = false;
    quint64 m_runningId = 0;
    quint64 m_nextId = 1ull << 40;   // well away from McpSession's ids
    QTimer *m_timeout = nullptr;
    FrameGrabber *m_grabber = nullptr;
    Done m_runningDone;
    QHash<quint64, std::shared_ptr<std::atomic<bool>>> m_active;   // running async calls
};

#endif // TOOLREGISTRY_H
