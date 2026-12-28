#include "ProjectTools.h"
#include "StudioTools.h"
#include "ToolRegistry.h"
#include "core/edit/EditCommands.h"
#include "core/edit/UndoStack.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QTimer>

namespace {
QString S(const char *s) { return QString::fromLatin1(s); }
QJsonObject bad(const QString &m) { return EditCommands::error(S("invalid_argument"), m); }
bool okay(const QJsonObject &r) { return r.value(S("ok")).toBool(); }

// "" or why a folder cannot take a new file
QString folderProblem(const QString &folder)
{
    const QFileInfo dir(folder);
    if (!QDir::isAbsolutePath(folder)) return S("A full path is needed.");
    return dir.isDir() && dir.isWritable() ? QString() : S("The folder is not there or cannot be written: %1").arg(folder);
}
bool plainName(const QString &n) { return !n.trimmed().isEmpty() && n.size() <= 100 && !n.contains(QLatin1Char('/')) && !n.startsWith(QLatin1Char('.')); }
} // namespace

ProjectTools::ProjectTools(StudioTools *studio, EditCommands *edit, QObject *parent) : QObject(parent), m_studio(studio), m_edit(edit) {}

void ProjectTools::registerTools(ToolRegistry *registry)
{
    using Mode = ToolRegistry::Mode;
    const auto spec = [](const char *n) { return ToolRegistry::loadSpec(S(n)); };
    // "" = ready; a drag, a dialog or a rebuild is in the way otherwise
    const auto busy = [this](bool projectNeeded) -> QJsonObject {
        const QJsonObject g = m_edit ? m_edit->readyError() : QJsonObject();
        const QString code = g.value(S("error")).toObject().value(S("code")).toString();
        return !projectNeeded && code == S("no_project") ? QJsonObject() : g;
    };

    registry->registerAsyncTool(spec("open_project"), Mode::Exclusive, [this, busy](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
        const QString path = a.value(S("path")).toString();
        if (!QDir::isAbsolutePath(path) || !path.endsWith(S(".gpucs"))) { done(bad(S("path: the full path of a .gpucs file is needed."))); return; }
        if (const QJsonObject g = busy(false); !g.isEmpty()) { done(g); return; }
        const QJsonObject r = m_studio->run(a, "projectOpen");
        if (!okay(r)) { done(r); return; }
        waitLoaded({{S("ok"), true}, {S("path"), path}}, QDateTime::currentMSecsSinceEpoch(), c, std::move(done));
    }, 120000);
    registry->registerAsyncTool(spec("new_project"), Mode::Exclusive, [this, busy](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
        const QString why = folderProblem(a.value(S("folder")).toString());
        if (!why.isEmpty()) { done(bad(S("folder: ") + why)); return; }
        if (!plainName(a.value(S("name")).toString())) { done(bad(S("name: a name without a folder is needed."))); return; }
        if (const QJsonObject g = busy(false); !g.isEmpty()) { done(g); return; }
        const QJsonObject r = m_studio->run(a, "projectNew");
        if (!okay(r)) { done(r); return; }
        waitLoaded(r, QDateTime::currentMSecsSinceEpoch(), c, std::move(done));
    }, 120000);
    registry->registerTool(spec("save_project"), Mode::Exclusive, [this, busy](const QJsonObject &a, const CallContext &) {
        if (a.contains(S("asFolder")) != a.contains(S("asName"))) return bad(S("Give both asFolder and asName, or none of them."));
        if (a.contains(S("asName"))) {
            const QString why = folderProblem(a.value(S("asFolder")).toString());
            if (!why.isEmpty()) return bad(S("asFolder: ") + why);
            if (!plainName(a.value(S("asName")).toString())) return bad(S("asName: a name without a folder is needed."));
        }
        if (const QJsonObject g = busy(true); !g.isEmpty()) return g;
        return m_studio->run(a, "projectSave");
    });

    registry->registerTool(spec("get_proxies"), Mode::Read, [this](const QJsonObject &a, const CallContext &) { return m_studio->run(a, "proxies"); });
    registry->registerTool(spec("manage_proxies"), Mode::Exclusive, [this, busy](const QJsonObject &a, const CallContext &) {
        const QString action = a.value(S("action")).toString();
        if (action == S("switch") && !a.contains(S("variant"))) return bad(S("variant is needed: a set of get_proxies, or \"\" for the original media."));
        if ((action == S("delete") || action == S("regenerate")) && a.value(S("variant")).toString().isEmpty()) return bad(S("variant is needed: a set of get_proxies."));
        if (action != S("create") && (a.contains(S("binItemIds")) || a.contains(S("clipIds")))) return bad(S("binItemIds and clipIds are for create only."));
        if (action == S("create") && !a.contains(S("format"))) return bad(S("format is needed, see get_proxies."));
        if (const QJsonObject g = busy(true); !g.isEmpty() && action != S("create") && action != S("cancel")) return g;
        return m_studio->run(a, "proxyAction");
    });

    registry->registerTool(spec("set_preview_scale"), Mode::Exclusive, [this, busy](const QJsonObject &a, const CallContext &) {
        const QJsonObject g = busy(true);
        return g.isEmpty() ? m_studio->run(a, "previewScale") : g;
    });

    registry->registerTool(spec("get_clip_monitor"), Mode::Read, [this](const QJsonObject &a, const CallContext &) { return m_studio->run(a, "monitorState"); });
    registry->registerAsyncTool(spec("set_clip_monitor"), Mode::Exclusive, [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
        const bool item = a.contains(S("binItemId")), timeline = a.contains(S("timelineId"));
        if (item && timeline) { done(bad(S("Give only one of binItemId and timelineId."))); return; }
        if (item || timeline) {
            const QJsonObject r = m_studio->run(a, "monitorOpen");
            if (!okay(r)) { done(r); return; }
        }
        waitMonitor(a, QDateTime::currentMSecsSinceEpoch() + 8000, c, std::move(done));
    }, 15000);

    registry->registerTool(spec("export_timelines"), Mode::Exclusive, [this, busy](const QJsonObject &a, const CallContext &) {
        const QString path = a.value(S("path")).toString(), format = a.value(S("format")).toString();
        if (!path.endsWith(QLatin1Char('.') + format, Qt::CaseInsensitive)) return bad(S("path: the file's name has to end with .%1").arg(format));
        const QString why = folderProblem(QFileInfo(path).path());
        if (!QDir::isAbsolutePath(path) || !why.isEmpty()) return bad(S("path: ") + (why.isEmpty() ? S("A full path is needed.") : why));
        if (QFileInfo::exists(path))
            return EditCommands::error(S("conflict"), S("There is a file of this name already, and an AI cannot write over it: choose another name."),
                                       {{S("reason"), S("exists")}, {S("path"), path}});
        if (const QJsonObject g = busy(true); !g.isEmpty()) return g;
        return m_studio->run(a, "exportTimelines");
    });
    registry->registerTool(spec("import_timelines"), Mode::Exclusive, [this, busy](const QJsonObject &a, const CallContext &c) {
        const QString path = a.value(S("path")).toString();
        if (!QDir::isAbsolutePath(path) || !QFileInfo(path).isFile()) return bad(S("path: the full path of an existing file is needed."));
        if (const QJsonObject g = busy(true); !g.isEmpty()) return g;
        UndoStack *history = m_edit ? m_edit->undoStack() : nullptr;
        if (history) history->setAttribution(S("ai"), c.clientName);
        QJsonObject r = m_studio->run(a, "importTimelines");
        if (history) history->setAttribution(S("user"), QString());
        if (okay(r) && m_edit) r.insert(S("revision"), double(m_edit->revision()));
        return r;
    });
}

void ProjectTools::waitLoaded(QJsonObject result, qint64 since, const CallContext &ctx, Done done)
{
    const QString reason = m_edit ? m_edit->busyReason() : QString();
    const qint64 waited = QDateTime::currentMSecsSinceEpoch() - since;
    const bool asks = reason.startsWith(S("modal_"));
    // (the loading begins a little after the call)
    if (waited < 300 || (!reason.isEmpty() && !asks && waited < 100000 && !(ctx.cancelled && *ctx.cancelled))) {
        QTimer::singleShot(100, this, [this, result, since, ctx, done = std::move(done)] { waitLoaded(result, since, ctx, done); });
        return;
    }
    const QJsonObject now = m_studio->run({}, "projectState");
    for (const char *k : {"project", "path"})
        if (now.contains(S(k)) && !asks) result.insert(S(k), now.value(S(k)));
    result.insert(S("ready"), reason.isEmpty());
    if (asks) result.insert(S("waitingFor"), S("The program shows the user a question; go on when they have answered it (get_status)."));
    else if (!reason.isEmpty()) result.insert(S("waitingFor"), reason);
    if (m_edit) result.insert(S("revision"), double(m_edit->revision()));
    done(result);
}

void ProjectTools::waitMonitor(const QJsonObject &args, qint64 until, const CallContext &ctx, Done done)
{
    const QJsonObject s = m_studio->run({}, "monitorState");
    if (okay(s) && !s.value(S("empty")).toBool() && !s.value(S("ready")).toBool()
            && QDateTime::currentMSecsSinceEpoch() < until && !(ctx.cancelled && *ctx.cancelled)) {
        QTimer::singleShot(50, this, [this, args, until, ctx, done = std::move(done)] { waitMonitor(args, until, ctx, done); });
        return;
    }
    done(okay(s) ? m_studio->run(args, "monitorSet") : s);
}
