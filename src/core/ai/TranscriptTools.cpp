#include "TranscriptTools.h"
#include "ToolRegistry.h"
#include "core/edit/EditCommands.h"

#include <QDateTime>
#include <QTimer>

namespace {
QString S(const char *s) { return QString::fromLatin1(s); }
QJsonObject with(QJsonObject o, const char *what)
{
    o.insert(S("do"), S(what));
    o.remove(S("expectedRevision"));
    return o;
}
bool pending(const QJsonObject &r)
{
    if (!r.value(S("ok")).toBool()) return false;
    const QString s = r.value(S("status")).toString();
    return s.isEmpty() ? r.value(S("running")).toInt() + r.value(S("waiting")).toInt() > 0 : s == S("running") || s == S("waiting");
}
} // namespace

TranscriptTools::TranscriptTools(EditCommands *edit, QObject *parent)
    : QObject(parent), m_edit(edit)
{
}

void TranscriptTools::registerTools(ToolRegistry *registry)
{
    using Mode = ToolRegistry::Mode;
    const auto spec = [](const char *n) { return ToolRegistry::loadSpec(S(n)); };
    const auto none = [] { return EditCommands::error(S("no_project"), S("Editing is not available.")); };
    const auto context = [](const CallContext &c) { EditContext e; e.source = c.source; e.clientName = c.clientName; return e; };

    // A file's text; without itemId the list of files. wait_s: until it is ready.
    registry->registerAsyncTool(spec("get_transcript"), Mode::Read, [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
        QJsonObject q = with(a, a.contains(S("itemId")) ? "get" : "list");
        q.remove(S("wait_s"));
        wait(q, QDateTime::currentMSecsSinceEpoch() + qint64(a.value(S("wait_s")).toDouble() * 1000), c, std::move(done));
    }, 130000);
    registry->registerTool(spec("search_transcripts"), Mode::Read, [this, none](const QJsonObject &a, const CallContext &) {
        return m_edit ? m_edit->transcripts(with(a, "search")) : none();
    });
    registry->registerTool(spec("transcribe"), Mode::Exclusive, [this, none](const QJsonObject &a, const CallContext &) {
        return m_edit ? m_edit->transcripts(with(a, "transcribe")) : none();
    });
    registry->registerTool(spec("get_subtitles"), Mode::Read, [this, none](const QJsonObject &a, const CallContext &) {
        return m_edit ? m_edit->subtitlesOf(a) : none();
    });
    for (const auto &[tool, what] : {std::pair{"create_subtitles", "create"}, {"edit_subtitles", "edit"}, {"delete_subtitle_track", "delete"}})
        registry->registerTool(spec(tool), Mode::Exclusive, [this, none, context, what = what](const QJsonObject &a, const CallContext &c) {
            return m_edit ? m_edit->subtitles(with(a, what), context(c)) : none();
        });
}

void TranscriptTools::wait(const QJsonObject &query, qint64 until, const CallContext &ctx, Done done)
{
    if (!m_edit) { done(EditCommands::error(S("no_project"), S("Editing is not available."))); return; }
    if (ctx.cancelled && *ctx.cancelled) { done(EditCommands::error(S("cancelled"), S("Cancelled."))); return; }
    const QJsonObject r = m_edit->transcripts(query);
    if (!pending(r) || QDateTime::currentMSecsSinceEpoch() >= until) { done(r); return; }
    if (ctx.progress && r.contains(S("progress"))) ctx.progress(r.value(S("progress")).toDouble(), QString());
    QTimer::singleShot(500, this, [this, query, until, ctx, done = std::move(done)] { wait(query, until, ctx, done); });
}
