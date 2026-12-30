#include "StudioTools.h"
#include "ToolRegistry.h"
#include "core/edit/EditCommands.h"
#include "core/edit/UndoStack.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTimer>

namespace {
QString S(const char *s) { return QString::fromLatin1(s); }
QJsonObject bad(const QString &m) { return EditCommands::error(S("invalid_argument"), m); }
QJsonObject exists(const QString &path)
{
    return EditCommands::error(S("conflict"), S("There is a file of this name already, and an AI cannot write over it: choose another name."),
                               {{S("reason"), S("exists")}, {S("path"), path}});
}
} // namespace

StudioTools::StudioTools(QObject *root, EditCommands *edit, QObject *parent) : QObject(parent), m_root(root), m_edit(edit) {}

QJsonObject StudioTools::run(QJsonObject args, const char *what) const
{
    args.insert(S("do"), S(what));
    args.remove(S("expectedRevision"));
    QVariant ret;
    if (!m_root || !QMetaObject::invokeMethod(m_root, "studioCommand", Qt::DirectConnection, Q_RETURN_ARG(QVariant, ret),
                                              Q_ARG(QVariant, QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact)))))
        return EditCommands::error(S("engine_error"), S("studioCommand could not be called"));
    QJsonObject o = QJsonDocument::fromJson(ret.toString().toUtf8()).object();
    if (o.isEmpty()) return EditCommands::error(S("engine_error"), S("studioCommand gave no answer"));
    o.insert(S("ok"), !o.contains(S("error")));
    return o;
}

void StudioTools::registerTools(ToolRegistry *registry)
{
    using Mode = ToolRegistry::Mode;
    const auto spec = [](const char *n) { return ToolRegistry::loadSpec(S(n)); };
    const auto pass = [&](const char *tool, Mode mode, const char *what) {
        registry->registerTool(spec(tool), mode, [this, what](const QJsonObject &a, const CallContext &) { return run(a, what); });
    };
    pass("get_render_settings", Mode::Read, "renderSettings");
    pass("cancel_render", Mode::Exclusive, "renderCancel");
    pass("list_luts", Mode::Read, "luts");
    pass("list_ai_models", Mode::Read, "models");
    pass("manage_ai_model", Mode::Exclusive, "model");

    registry->registerTool(spec("start_render"), Mode::Exclusive, [this](const QJsonObject &a, const CallContext &) {
        const QString folder = a.value(S("folder")).toString(), name = a.value(S("fileName")).toString();
        if (a.contains(S("folder")) && !QDir::isAbsolutePath(folder)) return bad(S("folder: a full path is needed."));
        if (a.contains(S("fileName")) && (name.trimmed().isEmpty() || name.contains(QLatin1Char('/')) || name.startsWith(QLatin1Char('.'))))
            return bad(S("fileName: a name without a folder is needed."));
        // first only what it would be: the page says the file's full path
        QJsonObject look = a;
        look.insert(S("look"), true);
        const QJsonObject r = run(look, "renderStart");
        if (!r.value(S("ok")).toBool() || !a.value(S("start")).toBool(true)) return r;
        const QString path = r.value(S("path")).toString(), srt = r.value(S("subtitleFile")).toString();
        const QFileInfo dir(QFileInfo(path).path());
        if (!dir.isDir() || !dir.isWritable()) return bad(S("The folder is not there or cannot be written: %1").arg(dir.filePath()));
        for (const QString &f : {path, srt}) if (!f.isEmpty() && QFileInfo::exists(f)) return exists(f);
        return run(a, "renderStart");
    });
    registry->registerTool(spec("manage_lut"), Mode::Exclusive, [this](const QJsonObject &a, const CallContext &) {
        const QString path = a.value(S("path")).toString(), action = a.value(S("action")).toString();
        if (action == S("import") || action == S("export")) {
            if (!QDir::isAbsolutePath(path) || !path.endsWith(S(".cube"), Qt::CaseInsensitive)) return bad(S("path: the full path of a .cube file is needed."));
            if (action == S("export") && QFileInfo::exists(path)) return exists(path);
        }
        return run(a, "lut");
    });
    registry->registerAsyncTool(spec("auto_colour"), Mode::Exclusive, [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
        if (const QJsonObject g = m_edit ? m_edit->readyError() : QJsonObject(); !g.isEmpty()) { done(g); return; }
        const QJsonObject r = run(a, "autoColour");
        if (!r.value(S("ok")).toBool()) { done(r); return; }
        waitResult("autoColourResult", nullptr, c, std::move(done));
    }, 180000);
    registry->registerAsyncTool(spec("track_window"), Mode::Exclusive, [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
        if (const QJsonObject g = m_edit ? m_edit->readyError() : QJsonObject(); !g.isEmpty()) { done(g); return; }
        UndoStack *history = m_edit ? m_edit->undoStack() : nullptr;
        if (history) history->setAttribution(S("ai"), c.clientName);
        QJsonObject r = run(a, "trackWindow");
        if (history) history->setAttribution(S("user"), QString());
        if (!r.contains(S("started"))) {                // refused, or the track was removed
            if (r.value(S("ok")).toBool()) {
                r.insert(S("undoable"), true);
                r.insert(S("revision"), double(m_edit ? m_edit->revision() : 0));
            }
            done(r);
            return;
        }
        waitResult("trackWindowResult", "trackWindowStop", c, std::move(done));
    }, 600000);
    // The objects of the recordings have an undo of their own; what uses them is an edit of the timeline.
    registry->registerTool(spec("list_objects"), Mode::Read, [this](const QJsonObject &a, const CallContext &) { return run(a, "objects"); });
    registry->registerTool(spec("change_object"), Mode::Exclusive, [this](const QJsonObject &a, const CallContext &) { return run(a, "objectChange"); });
    registry->registerAsyncTool(spec("add_object_point"), Mode::Exclusive, [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
        if (!a.contains(S("remove")) && !(a.contains(S("x")) && a.contains(S("y")))) { done(bad(S("x and y are needed (or remove)."))); return; }
        const QJsonObject r = run(a, "objectPoint");
        if (!r.value(S("ok")).toBool()) { done(r); return; }
        waitResult("objectPointResult", nullptr, c, std::move(done));
    }, 330000);
    registry->registerAsyncTool(spec("track_object"), Mode::Exclusive, [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
        const QJsonObject r = run(a, "objectTrack");
        if (!r.value(S("ok")).toBool()) { done(r); return; }
        waitResult("objectTrackResult", "objectTrackStop", c, std::move(done), QDateTime::currentMSecsSinceEpoch() + qint64(a.value(S("wait_s")).toDouble(120) * 1000));
    }, 630000);
    const auto uses = [this](const char *what, const QJsonObject &a, const CallContext &c) {
        if (const QJsonObject g = m_edit ? m_edit->readyError() : QJsonObject(); !g.isEmpty()) return g;
        UndoStack *history = m_edit ? m_edit->undoStack() : nullptr;
        if (history) history->setAttribution(S("ai"), c.clientName);
        QJsonObject r = run(a, what);
        if (history) history->setAttribution(S("user"), QString());
        if (r.value(S("ok")).toBool()) {
            r.insert(S("undoable"), r.value(S("changed")).toBool());
            r.insert(S("revision"), double(m_edit ? m_edit->revision() : 0));
        }
        return r;
    };
    registry->registerTool(spec("set_object_mask"), Mode::Exclusive, [uses](const QJsonObject &a, const CallContext &c) { return uses("objectMask", a, c); });
    registry->registerTool(spec("follow_object"), Mode::Exclusive, [uses](const QJsonObject &a, const CallContext &c) { return uses("objectFollow", a, c); });
    // wait_s: until nothing asked about is running any more
    registry->registerAsyncTool(spec("get_render_jobs"), Mode::Read, [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
        QJsonObject q = a;
        q.remove(S("wait_s"));
        wait(q, QDateTime::currentMSecsSinceEpoch() + qint64(a.value(S("wait_s")).toDouble() * 1000), c, std::move(done));
    }, 130000);
}

// The clip gets the LUT as one undo step named after the client. A call that was
// cancelled leaves the LUT in the list only.
void StudioTools::waitResult(const char *what, const char *stop, const CallContext &ctx, Done done, qint64 until)
{
    if (done && ctx.cancelled && *ctx.cancelled) {
        if (stop) run({}, stop);
        done(EditCommands::error(S("cancelled"), S("Cancelled.")));
        return;
    }
    UndoStack *history = m_edit ? m_edit->undoStack() : nullptr;
    if (history) history->setAttribution(S("ai"), ctx.clientName);
    QJsonObject r = run({}, what);
    if (history) history->setAttribution(S("user"), QString());
    if (r.value(S("working")).toBool()) {
        if (done && ctx.progress && r.contains(S("progress"))) ctx.progress(r.value(S("progress")).toDouble(), QString());
        if (done && until && QDateTime::currentMSecsSinceEpoch() >= until) { done(r); done = nullptr; }
        QTimer::singleShot(100, this, [this, what, stop, ctx, done = std::move(done), until] { waitResult(what, stop, ctx, done, until); });
        return;
    }
    if (r.value(S("ok")).toBool()) {
        r.insert(S("undoable"), true);
        r.insert(S("revision"), double(m_edit ? m_edit->revision() : 0));
    }
    if (done) done(r);
}

void StudioTools::wait(const QJsonObject &args, qint64 until, const CallContext &ctx, Done done)
{
    if (ctx.cancelled && *ctx.cancelled) { done(EditCommands::error(S("cancelled"), S("Cancelled."))); return; }
    const QJsonObject r = run(args, "renderJobs");
    if (r.value(S("active")).toInt() == 0 || QDateTime::currentMSecsSinceEpoch() >= until) { done(r); return; }
    if (ctx.progress) ctx.progress(r.value(S("jobs")).toArray().last().toObject().value(S("progress")).toDouble() / 100, QString());
    QTimer::singleShot(500, this, [this, args, until, ctx, done = std::move(done)] { wait(args, until, ctx, done); });
}
