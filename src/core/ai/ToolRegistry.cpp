#include "ToolRegistry.h"
#include "SchemaCheck.h"
#include "TimeArgs.h"
#include "TimeFmt.h"
#include "core/FrameRate.h"
#include "core/ProjectSettings.h"
#include "FrameGrabber.h"
#include "core/ClipEffects.h"
#include "core/GradeKeys.h"
#include "core/StillGallery.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QPointer>
#include <QStringList>
#include <QTimer>

#include <cmath>
#include <memory>
#include <optional>

using namespace McpTime;

namespace {

QJsonObject err(const QString &code, const QString &message, const QJsonObject &details = {})
{
    return EditCommands::error(code, message, details);
}

QJsonObject invalid(const QString &message, const QJsonObject &details = {})
{
    return err(QStringLiteral("invalid_argument"), message, details);
}

EditContext editContext(const CallContext &c)
{
    EditContext e;
    e.source = c.source;
    e.clientName = c.clientName;
    return e;
}

QStringList strList(const QJsonValue &v)
{
    QStringList out;
    for (const QJsonValue &x : v.toArray()) out << x.toString();
    return out;
}

std::optional<bool> optBool(const QJsonObject &a, const char *k)
{
    const QJsonValue v = a.value(QLatin1String(k));
    if (!v.isBool()) return std::nullopt;
    return v.toBool();
}

// {<base>_s, <base>_tc, <base>_frame} of a frame + fps.
void echoTime(QJsonObject *o, const QString &base, qint64 frame, double fps)
{
    o->insert(base + QStringLiteral("_s"), TimeFmt::secondsOfFrame(frame, fps));
    o->insert(base + QStringLiteral("_tc"), TimeFmt::timecodeOfFrame(frame, fps));
    o->insert(base + QStringLiteral("_frame"), double(frame));
}

void echoFps(QJsonObject *o, double fps)
{
    o->insert(QStringLiteral("fps"), fps);
    o->insert(QStringLiteral("fpsText"), fpsText(fps));
}

// Keyframe time inside one keyframes[]/times[] entry: time_s | time_tc |
// time_frame (timeline) or offset_s (from the clip start).
QJsonObject resolveKeyTime(const QJsonObject &o, double fps, EditCommands::KeyTime *out, const QString &prefix)
{
    TimeArg t;
    QJsonObject e = resolveTime(o, QStringLiteral("time"), fps, &t, prefix);
    if (!e.isEmpty()) return e;
    const bool off = o.contains(QStringLiteral("offset_s"));
    if (t.given == off)
        return invalid(QStringLiteral("%1 needs exactly one of time_s, time_tc, time_frame (timeline time) or offset_s "
                                      "(seconds from the clip start).").arg(prefix.isEmpty() ? QStringLiteral("each entry")
                                                                                            : prefix.left(prefix.size() - 1)));
    *out = EditCommands::KeyTime();
    if (off) {
        out->isOffset = true;
        out->offsetSec = o.value(QStringLiteral("offset_s")).toDouble();
    } else {
        out->frame = t.frame;
    }
    return {};
}

} // namespace

// ---------------------------------------------------------------- registry

ToolRegistry::ToolRegistry(EditCommands *edit, QObject *parent)
    : QObject(parent), m_edit(edit)
{
    m_timeout = new QTimer(this);
    m_timeout->setSingleShot(true);
    connect(m_timeout, &QTimer::timeout, this, [this] {
        if (!m_running) return;
        qWarning().noquote() << "ToolRegistry: tool call" << m_runningId << "timed out";
        Done d = std::move(m_runningDone);
        m_running = false;
        m_runningId = 0;
        if (d) d(err(QStringLiteral("timeout"), QStringLiteral("The tool did not finish in time; the app state may have "
                                                               "changed - read before retrying.")));
        pump();
    });
    registerEditTools();
}

ToolRegistry::~ToolRegistry() = default;

bool ToolRegistry::previewProbeActive() const
{
    return m_grabber && m_grabber->active();
}

double ToolRegistry::projectFps()
{
    int n = 30, d = 1;
    if (!FrameRate::parse(ProjectSettings::value(QStringLiteral("project/fps"), QStringLiteral("30")).toString(), n, d)) {
        n = 30;
        d = 1;
    }
    return double(n) / double(d);
}

QJsonObject ToolRegistry::loadSpec(const QString &name)
{
    QFile f(QStringLiteral(":/ai/schemas/%1.json").arg(name));
    if (!f.open(QIODevice::ReadOnly)) {
        qCritical().noquote() << "ToolRegistry: no schema file for" << name;
        return {};
    }
    QJsonParseError e;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &e);
    if (!d.isObject()) qCritical().noquote() << "ToolRegistry: bad schema file for" << name << e.errorString();
    return d.object();
}

void ToolRegistry::addTool(const QString &name, Tool t)
{
    if (name.isEmpty()) return;
    QJsonObject ann = t.spec.value(QStringLiteral("annotations")).toObject();
    if (t.mode == Mode::Read) ann.insert(QStringLiteral("readOnlyHint"), true);
    if (!ann.contains(QStringLiteral("readOnlyHint"))) ann.insert(QStringLiteral("readOnlyHint"), false);
    if (!ann.contains(QStringLiteral("destructiveHint"))) ann.insert(QStringLiteral("destructiveHint"), false);
    if (!ann.contains(QStringLiteral("openWorldHint"))) ann.insert(QStringLiteral("openWorldHint"), false);
    t.spec.insert(QStringLiteral("annotations"), ann);
    for (const char *k : {"inputSchema", "outputSchema"}) {
        if (!t.spec.contains(QLatin1String(k))) continue;
        const QString e = SchemaCheck::checkSubset(t.spec.value(QLatin1String(k)).toObject());
        if (!e.isEmpty()) qCritical().noquote() << "ToolRegistry:" << name << k << "outside the schema subset:" << e;
    }
    if (!m_tools.contains(name)) m_order.append(name);
    m_tools.insert(name, std::move(t));
}

void ToolRegistry::registerTool(const QJsonObject &spec, Mode mode, SyncHandler handler)
{
    Tool t;
    t.spec = spec;
    t.mode = mode;
    t.sync = std::move(handler);
    addTool(spec.value(QStringLiteral("name")).toString(), std::move(t));
}

void ToolRegistry::registerAsyncTool(const QJsonObject &spec, Mode mode, AsyncHandler handler, int timeoutMs)
{
    Tool t;
    t.spec = spec;
    t.mode = mode;
    t.async = std::move(handler);
    t.timeoutMs = timeoutMs;
    addTool(spec.value(QStringLiteral("name")).toString(), std::move(t));
}

void ToolRegistry::registerReadTool(const QJsonObject &spec, ReadHandler handler)
{
    registerTool(spec, Mode::Read, [h = std::move(handler)](const QJsonObject &args, const CallContext &) {
        return h(args);
    });
}

bool ToolRegistry::isReadOnly(const QString &name) const
{
    const auto it = m_tools.constFind(name);
    if (it == m_tools.constEnd()) return false;
    return it->spec.value(QStringLiteral("annotations")).toObject().value(QStringLiteral("readOnlyHint")).toBool();
}

QJsonArray ToolRegistry::list(bool readOnlyMode) const
{
    QJsonArray out;
    // Read tools first (registration order), then the edit tools.
    for (int pass = 0; pass < 2; ++pass) {
        for (const QString &n : m_order) {
            const Tool &t = m_tools[n];
            const bool ro = isReadOnly(n);
            if ((pass == 0) != ro) continue;
            if (readOnlyMode && !ro) continue;
            out.append(t.spec);
        }
    }
    return out;
}

QJsonObject ToolRegistry::validate(const Tool &t, const QJsonObject &args) const
{
    const QString e = SchemaCheck::validate(t.spec.value(QStringLiteral("inputSchema")).toObject(), args);
    if (!e.isEmpty()) return invalid(e);
    if (t.mode == Mode::Exclusive && args.contains(QStringLiteral("expectedRevision")) && m_edit) {
        const qint64 expected = qint64(args.value(QStringLiteral("expectedRevision")).toDouble());
        const qint64 actual = m_edit->revision();
        if (expected != actual)
            return err(QStringLiteral("conflict"),
                       QStringLiteral("The timeline changed (revision %1, expected %2). Read it again before editing.")
                           .arg(actual).arg(expected),
                       QJsonObject{{QStringLiteral("expected"), double(expected)}, {QStringLiteral("actual"), double(actual)}});
    }
    return {};
}

quint64 ToolRegistry::call(const QString &name, const QJsonObject &args, const CallContext &ctx, Done done,
                           quint64 callId)
{
    if (callId == 0) callId = m_nextId++;
    const auto it = m_tools.constFind(name);
    if (it == m_tools.constEnd()) {
        done(err(QStringLiteral("not_found"), QStringLiteral("Unknown tool %1").arg(name)));
        return callId;
    }
    Pending p{callId, name, args, ctx, std::move(done)};
    if (it->mode == Mode::Read) {
        start(p);
        return callId;
    }
    m_queue.append(std::move(p));
    pump();
    return callId;
}

void ToolRegistry::cancel(quint64 callId)
{
    if (const auto running = m_active.value(callId)) running->store(true);
    for (int i = 0; i < m_queue.size(); ++i) {
        if (m_queue.at(i).id != callId) continue;
        Pending p = m_queue.takeAt(i);
        if (p.done) p.done(err(QStringLiteral("cancelled"), QStringLiteral("Cancelled before it started.")));
        return;
    }
}

void ToolRegistry::pump()
{
    while (!m_running && !m_queue.isEmpty()) {
        Pending p = m_queue.takeFirst();
        start(p);   // a sync tool finishes inside; an async one sets m_running
    }
}

void ToolRegistry::start(const Pending &p)
{
    const Tool &t = m_tools[p.name];
    // Gate (AI pause) when the call STARTS: a queued call is refused too.
    if (m_gate) {
        const QJsonObject g = m_gate(p.name, p.ctx);
        if (!g.isEmpty()) {
            p.done(g);
            return;
        }
    }
    const QJsonObject v = validate(t, p.args);
    if (!v.isEmpty()) {
        p.done(v);
        return;
    }
    if (t.sync) {
        p.done(t.sync(p.args, p.ctx));
        return;
    }
    // Async: an Exclusive one holds the queue until done/timeout.
    const bool exclusive = t.mode == Mode::Exclusive;
    auto finished = std::make_shared<bool>(false);
    const quint64 id = p.id;
    if (exclusive) {
        m_running = true;
        m_runningId = id;
        m_runningDone = p.done;
        m_timeout->start(t.timeoutMs);
    }
    QPointer<ToolRegistry> self(this);
    Done userDone = p.done;
    CallContext ctx = p.ctx;
    ctx.cancelled = std::make_shared<std::atomic<bool>>(false);
    m_active.insert(id, ctx.cancelled);
    t.async(p.args, ctx, [self, finished, id, exclusive, userDone](const QJsonObject &r) {
        if (*finished) return;
        *finished = true;
        if (!self) return;
        self->m_active.remove(id);
        if (exclusive) {
            if (!self->m_running || self->m_runningId != id) return;   // timed out already
            self->m_timeout->stop();
            self->m_running = false;
            self->m_runningId = 0;
            self->m_runningDone = nullptr;
        }
        userDone(r);
        if (exclusive && !self->m_pumpQueued) {
            self->m_pumpQueued = true;
            QMetaObject::invokeMethod(self, [self] {
                if (!self) return;
                self->m_pumpQueued = false;
                self->pump();
            }, Qt::QueuedConnection);
        }
    });
}

QJsonObject ToolRegistry::callSync(const QString &name, const QJsonObject &args, const CallContext &ctx)
{
    const auto it = m_tools.constFind(name);
    if (it == m_tools.constEnd()) return err(QStringLiteral("not_found"), QStringLiteral("Unknown tool %1").arg(name));
    if (!it->sync) return err(QStringLiteral("unsupported"), QStringLiteral("%1 completes asynchronously").arg(name));
    if (it->mode == Mode::Exclusive && (m_running || !m_queue.isEmpty()))
        return err(QStringLiteral("busy"), QStringLiteral("Another edit is running."),
                   QJsonObject{{QStringLiteral("reason"), QStringLiteral("tool_running")},
                               {QStringLiteral("retryAfterMs"), 100}});
    QJsonObject out;
    bool got = false;
    call(name, args, ctx, [&out, &got](const QJsonObject &r) { out = r; got = true; });
    return got ? out : err(QStringLiteral("busy"), QStringLiteral("Queued."));
}

// ---------------------------------------------------------------- edit tools

void ToolRegistry::registerEditTools()
{
    using S = QString;
    auto reg = [this](const char *name, SyncHandler h) {
        const QJsonObject spec = loadSpec(QString::fromLatin1(name));
        registerTool(spec, Mode::Exclusive, std::move(h));
    };
    auto noEdit = [] { return err(QStringLiteral("no_project"), QStringLiteral("Editing is not available.")); };

    reg("set_clip_effects", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->setClipEffects(a.value(S("clipId")).toString(), a.value(S("effects")).toArray(),
                                      a.value(S("label")).toString(), editContext(c));
    });
    reg("set_clip_grade", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->setClipGrade(a.value(S("clipId")).toString(), a.value(S("grade")),
                                    a.value(S("label")).toString(), editContext(c));
    });
    reg("add_effect", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->addEffect(strList(a.value(S("clipIds"))), a.value(S("effect")).toObject(), editContext(c));
    });
    reg("set_effect_params", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->setEffectParams(a.value(S("clipId")).toString(), a.value(S("effectId")).toString(),
                                       a.value(S("params")).toObject(), a.value(S("label")).toString(), editContext(c));
    });
    reg("set_effect_enabled", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->setEffectEnabled(a.value(S("clipId")).toString(), a.value(S("effectId")).toString(),
                                        a.value(S("enabled")).toBool(), editContext(c));
    });
    reg("remove_effect", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->removeEffect(a.value(S("clipId")).toString(), a.value(S("effectId")).toString(), editContext(c));
    });
    reg("delete_clips", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->deleteClips(strList(a.value(S("clipIds"))), optBool(a, "ripple"), optBool(a, "rippleAllTracks"),
                                   editContext(c));
    });
    reg("set_clip_speed", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->setClipSpeed(strList(a.value(S("clipIds"))), a.value(S("speed")).toDouble(), optBool(a, "ripple"), editContext(c));
    });
    const auto transitionArgs = [](const QJsonObject &a, QJsonObject *o) -> QJsonObject {
        for (const char *k : {"type", "border", "invert"})
            if (a.contains(S(k))) o->insert(S(k), a.value(S(k)));
        const bool s = a.contains(S("duration_s")), f = a.contains(S("duration_frames"));
        if (s && f) return invalidArg(S("Give only one of duration_s and duration_frames."));
        const double fps = projectFps();
        if (s) o->insert(S("duration"), std::max(1.0, std::round(a.value(S("duration_s")).toDouble() * fps)) / fps);
        if (f) o->insert(S("duration"), a.value(S("duration_frames")).toDouble() / fps);
        return {};
    };
    reg("add_transition", [this, noEdit, transitionArgs](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        QJsonObject o;
        const QJsonObject e = transitionArgs(a, &o);
        return !e.isEmpty() ? e : m_edit->addTransition(a.value(S("clipId")).toString(), a.value(S("toClipId")).toString(), o, editContext(c));
    });
    reg("set_transition", [this, noEdit, transitionArgs](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        QJsonObject o;
        const QJsonObject e = transitionArgs(a, &o);
        return !e.isEmpty() ? e : m_edit->setTransition(a.value(S("clipId")).toString(), o, editContext(c));
    });
    reg("remove_transition", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->removeTransition(a.value(S("clipId")).toString(), editContext(c));
    });
    reg("split_clips", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        const double fps = projectFps();
        TimeArg at;
        QJsonObject e = resolveTime(a, S("at"), fps, &at);
        if (!e.isEmpty()) return e;
        QJsonObject r = m_edit->splitClips(at.given ? at.seconds : -1, strList(a.value(S("clipIds"))),
                                           a.value(S("trackId")).toString(), a.value(S("allTracks")).toBool(false),
                                           editContext(c));
        if (r.value(S("ok")).toBool()) {
            const double t = r.value(S("at_s")).toDouble();
            echoTime(&r, S("at"), at.given ? at.frame : TimeFmt::frameOf(t, fps), fps);
            if (!at.given) r.insert(S("at_s"), t);   // the playhead as it was (ms precision)
            echoFps(&r, fps);
            if (at.snapped) r.insert(S("snappedFrom_s"), at.requestedSeconds);
        }
        return r;
    });
    reg("move_clips", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        TimeArg start;
        const QJsonObject e = resolveTime(a, S("start"), projectFps(), &start);
        if (!e.isEmpty()) return e;
        if (!start.given && !a.contains(S("trackId"))) return invalid(S("Give a new start, a trackId, or both."));
        return m_edit->moveClips(strList(a.value(S("clipIds"))), start.given ? std::optional<double>(start.seconds) : std::nullopt,
                                 a.value(S("trackId")).toString(), editContext(c));
    });
    reg("trim_clip", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        TimeArg at;
        const QJsonObject e = resolveTime(a, S("at"), projectFps(), &at);
        if (!e.isEmpty()) return e;
        if (!at.given) return invalid(S("One of at_s, at_tc or at_frame is required."));
        return m_edit->trimClip(a.value(S("clipId")).toString(), a.value(S("side")).toString(), at.seconds, optBool(a, "ripple"), editContext(c));
    });
    reg("trim_to_playhead", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        QJsonObject r = m_edit->trimToPlayhead(a.value(S("side")).toString(), editContext(c));
        if (r.value(S("ok")).toBool()) {
            const double fps = projectFps();
            const double t = r.value(S("at_s")).toDouble();
            echoTime(&r, S("at"), TimeFmt::frameOf(t, fps), fps);
            r.insert(S("at_s"), t);
            echoFps(&r, fps);
        }
        return r;
    });
    reg("add_track", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->addTrack(a.value(S("type")).toString(), a.value(S("name")).toString(), editContext(c));
    });
    reg("delete_tracks", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->deleteTracks(strList(a.value(S("trackIds"))), a.value(S("includeLinked")).toBool(true),
                                    editContext(c));
    });
    reg("set_track", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        static const QStringList props = {S("volume"), S("pan"), S("muted"), S("solo"), S("hidden"), S("locked"), S("name")};
        QString prop;
        for (const QString &p : props) {
            if (!a.contains(p)) continue;
            if (!prop.isEmpty())
                return invalid(S("set_track takes exactly one property per call (got %1 and %2); make one call each.")
                                   .arg(prop, p));
            prop = p;
        }
        if (prop.isEmpty()) return invalid(S("One of volume, pan, muted, solo, hidden, locked, name is required."));
        return m_edit->setTrackProperty(a.value(S("trackId")).toString(), prop, a.value(prop), editContext(c));
    });

    // ---- multiple timelines (TimelineStore) ----
    reg("switch_timeline", [this, noEdit](const QJsonObject &a, const CallContext &) {
        if (!m_edit) return noEdit();
        return m_edit->switchTimeline(a.value(S("timelineId")).toString());
    });
    reg("create_timeline", [this, noEdit](const QJsonObject &a, const CallContext &) {
        if (!m_edit) return noEdit();
        QJsonObject opts = a;
        opts.remove(S("name"));
        opts.remove(S("duplicateOf"));
        opts.remove(S("expectedRevision"));
        return m_edit->createTimeline(a.value(S("name")).toString(), a.value(S("duplicateOf")).toString(), opts);
    });
    reg("set_timeline_settings", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        QJsonObject args = a;
        args.remove(S("timelineId"));
        args.remove(S("expectedRevision"));
        return m_edit->setTimelineSettings(a.value(S("timelineId")).toString(), args, editContext(c));
    });
    reg("rename_timeline", [this, noEdit](const QJsonObject &a, const CallContext &) {
        if (!m_edit) return noEdit();
        return m_edit->renameTimeline(a.value(S("timelineId")).toString(), a.value(S("name")).toString());
    });
    reg("delete_timeline", [this, noEdit](const QJsonObject &a, const CallContext &) {
        if (!m_edit) return noEdit();
        return m_edit->deleteTimeline(a.value(S("timelineId")).toString());
    });
    reg("undo", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->undo(a.value(S("expectLabel")).toString(), editContext(c));
    });
    reg("redo", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        return m_edit->redo(a.value(S("expectLabel")).toString(), editContext(c));
    });

    // ---- keyframes
    reg("set_keyframes", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        const double fps = projectFps();
        QList<EditCommands::KeyPoint> pts;
        const QJsonArray arr = a.value(S("keyframes")).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            const QJsonObject o = arr.at(i).toObject();
            EditCommands::KeyPoint p;
            QJsonObject e = resolveKeyTime(o, fps, &p.time, S("keyframes[%1].").arg(i));
            if (!e.isEmpty()) return e;
            p.value = o.value(S("value")).toDouble();
            p.hold = o.value(S("hold")).toBool(false);
            pts.append(p);
        }
        QJsonObject r = m_edit->setKeyframes(a.value(S("clipId")).toString(), a.value(S("effectId")).toString(),
                                             a.value(S("param")).toString(), pts, a.value(S("replace")).toBool(false),
                                             fps, editContext(c));
        if (r.value(S("ok")).toBool()) echoFps(&r, fps);
        return r;
    });
    reg("remove_keyframes", [this, noEdit](const QJsonObject &a, const CallContext &c) {
        if (!m_edit) return noEdit();
        const double fps = projectFps();
        QList<EditCommands::KeyTime> times;
        const QJsonArray arr = a.value(S("times")).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            EditCommands::KeyTime t;
            QJsonObject e = resolveKeyTime(arr.at(i).toObject(), fps, &t, S("times[%1].").arg(i));
            if (!e.isEmpty()) return e;
            times.append(t);
        }
        std::optional<double> sv;
        if (a.contains(S("staticValue"))) sv = a.value(S("staticValue")).toDouble();
        QJsonObject r = m_edit->removeKeyframes(a.value(S("clipId")).toString(), a.value(S("effectId")).toString(),
                                                a.value(S("param")).toString(), times, a.value(S("all")).toBool(false),
                                                sv, fps, editContext(c));
        if (r.value(S("ok")).toBool()) echoFps(&r, fps);
        return r;
    });

    // ---- reads that need EditCommands
    registerTool(loadSpec(S("list_keyframes")), Mode::Read, [this, noEdit](const QJsonObject &a, const CallContext &) {
        if (!m_edit) return noEdit();
        QJsonObject r = m_edit->listKeyframes(a.value(S("clipId")).toString(), a.value(S("effectId")).toString(),
                                              a.value(S("param")).toString(), projectFps());
        return r;
    });
    registerTool(loadSpec(S("get_undo_history")), Mode::Read, [this, noEdit](const QJsonObject &a, const CallContext &) {
        if (!m_edit) return noEdit();
        return m_edit->undoHistory(a.contains(S("limit")) ? a.value(S("limit")).toInt() : 50);
    });

    // ---- playhead (async: answers once the seek has landed)
    registerAsyncTool(loadSpec(S("set_playhead")), Mode::Exclusive,
                      [this, noEdit](const QJsonObject &a, const CallContext &, Done done) {
        if (!m_edit) { done(noEdit()); return; }
        const double fps = projectFps();
        TimeArg pos;
        QJsonObject e = resolveTime(a, S("position"), fps, &pos);
        if (!e.isEmpty()) { done(e); return; }
        if (!pos.given) {
            done(invalid(S("One of position_s, position_tc or position_frame is required.")));
            return;
        }
        QJsonObject r = m_edit->setPlayhead(pos.seconds);
        if (!r.value(S("ok")).toBool()) { done(r); return; }
        const bool wait = a.value(S("wait")).toBool(true);
        QPointer<EditCommands> edit(m_edit);
        auto finish = [edit, pos, fps, r](bool settled) {
            QJsonObject out{{S("ok"), true}};
            const qint64 ms = edit ? edit->playheadMs() : qint64(r.value(S("position_ms")).toDouble());
            const qint64 frame = TimeFmt::frameOf(ms / 1000.0, fps);
            echoTime(&out, S("position"), frame, fps);
            echoFps(&out, fps);
            out.insert(S("requested"), QJsonObject{{S("position_s"), pos.requestedSeconds},
                                                   {S("frame"), double(pos.frame)},
                                                   {S("form"), pos.form}});
            out.insert(S("snapped"), pos.snapped);
            // The engine keeps the playhead inside the timeline (last frame).
            out.insert(S("clamped"), frame != pos.frame);
            out.insert(S("playing"), r.value(S("playing")));
            out.insert(S("settled"), settled);
            if (edit) out.insert(S("revision"), double(edit->revision()));
            return out;
        };
        if (!wait) { done(finish(false)); return; }
        // Poll the engine's "seek landed" flag (no new signal in the seek /
        // ASYNC_DONE path): 20 ms steps, at most 3 s.
        auto *poll = new QTimer(this);
        poll->setInterval(20);
        auto clock = std::make_shared<QElapsedTimer>();
        clock->start();
        connect(poll, &QTimer::timeout, this, [poll, clock, edit, finish, done] {
            const bool landed = !edit || !edit->seekInFlight();
            if (!landed && clock->elapsed() < 3000) return;
            poll->stop();
            poll->deleteLater();
            done(finish(landed));
        });
        poll->start();
    }, 10000);

    // ---- play / pause, after an optional jump (async: the jump has to land first)
    registerAsyncTool(loadSpec(S("set_playback")), Mode::Exclusive,
                      [this, noEdit](const QJsonObject &a, const CallContext &, Done done) {
        if (!m_edit) { done(noEdit()); return; }
        const double fps = projectFps();
        const bool play = a.value(S("playing")).toBool();
        TimeArg pos;
        QJsonObject e = resolveTime(a, S("position"), fps, &pos);
        if (!e.isEmpty()) { done(e); return; }
        QPointer<EditCommands> edit(m_edit);
        auto finish = [edit, fps, done](const QJsonObject &first, bool wasPlaying) {
            if (!first.value(S("ok")).toBool()) { done(first); return; }
            QJsonObject out{{S("ok"), true}, {S("playing"), first.value(S("playing"))}, {S("wasPlaying"), wasPlaying}};
            echoTime(&out, S("position"), TimeFmt::frameOf((edit ? edit->playheadMs() : 0) / 1000.0, fps), fps);
            echoFps(&out, fps);
            done(out);
        };
        if (!pos.given) {
            const QJsonObject r = m_edit->setPlayback(play);
            finish(r, r.value(S("wasPlaying")).toBool());
            return;
        }
        const QJsonObject stop = m_edit->setPlayback(false);    // (no sound from the old place on the way)
        if (!stop.value(S("ok")).toBool()) { done(stop); return; }
        const bool was = stop.value(S("wasPlaying")).toBool();
        const QJsonObject jump = m_edit->setPlayhead(pos.seconds);
        if (!jump.value(S("ok")).toBool()) { done(jump); return; }
        auto *poll = new QTimer(this);
        poll->setInterval(20);
        auto clock = std::make_shared<QElapsedTimer>();
        clock->start();
        connect(poll, &QTimer::timeout, this, [poll, clock, edit, play, was, finish] {
            if (edit && edit->seekInFlight() && clock->elapsed() < 3000) return;
            poll->stop();
            poll->deleteLater();
            finish(edit ? edit->setPlayback(play) : QJsonObject(), was);
        });
        poll->start();
    }, 10000);

    // ---- preview_frame: look at the preview (async; Exclusive = serialised
    // with edits and set_playhead, but readOnlyHint true: listed in read-only
    // mode). The images travel under "_content" (AiControl moves them into
    // the MCP result's content items).
    m_grabber = new FrameGrabber(m_edit, this);
    registerAsyncTool(loadSpec(S("preview_frame")), Mode::Exclusive,
                      [this, noEdit](const QJsonObject &a, const CallContext &, Done done) {
        if (!m_edit) { done(noEdit()); return; }
        const double fps = projectFps();
        FrameGrabber::Request req;
        req.fps = fps;
        req.maxDimension = a.contains(S("maxDimension")) ? a.value(S("maxDimension")).toInt() : 768;
        req.format = a.contains(S("format")) ? a.value(S("format")).toString() : S("jpeg");
        req.quality = a.contains(S("quality")) ? a.value(S("quality")).toInt() : 85;
        req.restorePlayhead = a.value(S("restorePlayhead")).toBool(true);
        TimeArg t;
        QJsonObject e = resolveTime(a, S("time"), fps, &t);
        if (!e.isEmpty()) { done(e); return; }
        if (a.contains(S("times"))) {
            if (t.given) {
                done(invalid(S("Give either `times` or one of time_s / time_tc / time_frame, not both.")));
                return;
            }
            const QJsonArray arr = a.value(S("times")).toArray();
            for (int i = 0; i < arr.size(); ++i) {
                TimeArg ti;
                e = resolveTime(arr.at(i).toObject(), S("time"), fps, &ti, S("times[%1].").arg(i));
                if (!e.isEmpty()) { done(e); return; }
                if (!ti.given) {
                    done(invalid(S("times[%1] needs one of time_s, time_tc or time_frame.").arg(i)));
                    return;
                }
                req.frames.append(ti.frame);
            }
        } else if (t.given) {
            req.frames.append(t.frame);
        }
        m_grabber->grab(req, std::move(done));
    }, 30000);
}

// ---- the Gallery (Colour tab): stills to compare with and to take a grade from
void ToolRegistry::setGallery(StillGallery *g)
{
    const bool first = !m_gallery;
    m_gallery = g;
    if (first && g) registerGalleryTools();
}

namespace {

// What list_stills shows of one still.
QJsonObject stillRow(const QVariant &v)
{
    QJsonObject o = QJsonObject::fromVariantMap(v.toMap());
    o.remove(QStringLiteral("file"));
    return o;
}

// The clip whose grade a still at `seconds` keeps: `wanted`, else the topmost
// one of the visible video tracks. {} = none there.
QJsonObject clipForStill(const QJsonObject &state, const QString &wanted, double seconds)
{
    const QJsonArray clips = state.value(QStringLiteral("clips")).toArray();
    if (!wanted.isEmpty()) {
        for (const QJsonValue &c : clips)
            if (c.toObject().value(QStringLiteral("clipId")).toString() == wanted) return c.toObject();
        return {};
    }
    for (const QJsonValue &tv : state.value(QStringLiteral("tracks")).toArray()) {
        const QJsonObject t = tv.toObject();
        if (t.value(QStringLiteral("type")).toString() != QLatin1String("video") || t.value(QStringLiteral("hidden")).toBool()
            || t.value(QStringLiteral("disabled")).toBool()) continue;
        QJsonObject hit;
        for (const QJsonValue &cv : clips) {
            const QJsonObject c = cv.toObject();
            const double s = c.value(QStringLiteral("startTime")).toDouble();
            // inside a transition the later clip is the one coming in: the last hit wins
            if (c.value(QStringLiteral("trackId")) == t.value(QStringLiteral("trackId")) && seconds >= s - 1e-6
                && seconds < s + c.value(QStringLiteral("durationSeconds")).toDouble() - 1e-6) {
                if (hit.isEmpty() || s > hit.value(QStringLiteral("startTime")).toDouble()) hit = c;
            }
        }
        if (!hit.isEmpty()) return hit;
    }
    return {};
}

QJsonObject regionArg(const QJsonObject &a, const char *key, QRectF *out)
{
    const QJsonValue v = a.value(QLatin1String(key));
    *out = QRectF(0, 0, 1, 1);
    if (!v.isObject()) return {};
    const QJsonObject r = v.toObject();
    const QRectF q(r.value(QStringLiteral("x")).toDouble(), r.value(QStringLiteral("y")).toDouble(),
                   r.value(QStringLiteral("width")).toDouble(), r.value(QStringLiteral("height")).toDouble());
    if (q.width() <= 0 || q.height() <= 0 || q.right() > 1.0001 || q.bottom() > 1.0001)
        return invalid(QStringLiteral("%1 must lie inside the picture (fractions 0..1, width and height above 0).").arg(QLatin1String(key)));
    *out = q;
    return {};
}

} // namespace

void ToolRegistry::registerGalleryTools()
{
#define S(x) QStringLiteral(x)
    const auto unknown = [](const QString &id) {
        return err(QStringLiteral("not_found"), QStringLiteral("No still %1 in the Gallery (see list_stills).").arg(id));
    };
    const auto noProject = [this]() -> QJsonObject {
        if (!m_edit || !m_gallery) return err(S("no_project"), S("No project / timeline is open."));
        const QString r = m_edit->busyReason();
        if (r == QLatin1String("no_timeline") || r == QLatin1String("no_project"))
            return err(S("no_project"), S("No project / timeline is open."));
        return {};
    };

    registerTool(loadSpec(S("list_stills")), Mode::Read, [this, unknown, noProject](const QJsonObject &a, const CallContext &) {
        if (const QJsonObject e = noProject(); !e.isEmpty()) return e;
        const QString only = a.value(S("stillId")).toString();
        QJsonArray rows;
        for (const QVariant &v : m_gallery->stills()) {
            QJsonObject o = stillRow(v);
            const QString id = o.value(S("id")).toString();
            if (!only.isEmpty() && id != only) continue;
            if (!only.isEmpty()) o.insert(S("grade"), m_gallery->entry(id).value(S("grade")));
            rows.append(o);
        }
        if (!only.isEmpty() && rows.isEmpty()) return unknown(only);
        return QJsonObject{{S("ok"), true}, {S("stills"), rows}};
    });

    registerAsyncTool(loadSpec(S("save_still")), Mode::Exclusive, [this, noProject](const QJsonObject &a, const CallContext &, Done done) {
        if (const QJsonObject e = noProject(); !e.isEmpty()) { done(e); return; }
        const double fps = projectFps();
        TimeArg t;
        if (const QJsonObject e = resolveTime(a, S("time"), fps, &t); !e.isEmpty()) { done(e); return; }
        const QString wanted = a.value(S("clipId")).toString();
        const QJsonObject state = m_edit->timelineState();
        if (!wanted.isEmpty() && clipForStill(state, wanted, 0).isEmpty()) {
            done(err(S("not_found"), S("No clip %1").arg(wanted)));
            return;
        }
        FrameGrabber::Request req;
        req.fps = fps;
        req.maxDimension = 64;                // the picture itself is not returned
        if (t.given) req.frames.append(t.frame);
        auto id = std::make_shared<QString>();
        const QString name = a.value(S("name")).toString();
        const QJsonObject listed = m_edit->listTimelines();
        QString timeline;
        for (const QJsonValue &v : listed.value(S("timelines")).toArray())
            if (v.toObject().value(S("active")).toBool()) timeline = v.toObject().value(S("name")).toString();
        req.onImage = [this, id, name, wanted, state, fps, timeline](const QImage &img, qint64 frame) {
            if (!m_gallery) return;
            const QJsonObject clip = clipForStill(state, wanted, TimeFmt::secondsOfFrame(frame, fps));
            const QJsonArray fx = QJsonDocument::fromJson(clip.value(S("effects")).toString().toUtf8()).array();
            // a keyframed grade: the still keeps what the picture shows
            const double media = clip.value(S("sourceOffset")).toDouble()
                                 + (TimeFmt::secondsOfFrame(frame, fps) - clip.value(S("startTime")).toDouble()) * clip.value(S("speed")).toDouble(1.0);
            *id = m_gallery->add(img, {{S("name"), name}, {S("clipName"), clip.value(S("itemName")).toString()},
                                       {S("timeline"), timeline}, {S("timecode"), TimeFmt::timecodeOfFrame(frame, fps)},
                                       {S("grade"), GradeKeys::at(ClipEffects::gradeOf(fx), media).toVariantMap()}});
        };
        m_grabber->grab(req, [this, id, done](const QJsonObject &r) {
            if (!r.value(S("ok")).toBool()) { done(r); return; }
            if (id->isEmpty()) { done(err(S("engine_error"), S("The still could not be saved."))); return; }
            QJsonObject row;
            if (m_gallery)
                for (const QVariant &v : m_gallery->stills())
                    if (v.toMap().value(S("id")).toString() == *id) row = stillRow(v);
            QJsonObject out{{S("ok"), true}, {S("still"), row}, {S("previewScale"), r.value(S("previewScale"))},
                            {S("playheadRestored"), r.value(S("playheadRestored"))}};
            done(out);
        });
    }, 30000);

    registerAsyncTool(loadSpec(S("compare_still")), Mode::Exclusive, [this, unknown, noProject](const QJsonObject &a, const CallContext &, Done done) {
        if (const QJsonObject e = noProject(); !e.isEmpty()) { done(e); return; }
        const QString id = a.value(S("stillId")).toString();
        if (m_gallery->entry(id).isEmpty()) { done(unknown(id)); return; }
        const double fps = projectFps();
        TimeArg t;
        if (const QJsonObject e = resolveTime(a, S("time"), fps, &t); !e.isEmpty()) { done(e); return; }
        QRectF stillRegion, region;
        if (const QJsonObject e = regionArg(a, "region", &region); !e.isEmpty()) { done(e); return; }
        if (const QJsonObject e = regionArg(a, "stillRegion", &stillRegion); !e.isEmpty()) { done(e); return; }
        if (!a.contains(S("stillRegion"))) stillRegion = region;
        const QImage still = m_gallery->image(id);
        if (still.isNull()) { done(err(S("not_found"), S("The picture file of still %1 is missing.").arg(id))); return; }
        FrameGrabber::Request req;
        req.fps = fps;
        if (t.given) req.frames.append(t.frame);
        req.format = a.contains(S("format")) ? a.value(S("format")).toString() : S("jpeg");
        req.quality = 90;
        const int maxDim = a.contains(S("maxDimension")) ? a.value(S("maxDimension")).toInt() : 768;
        auto numbers = std::make_shared<QJsonObject>();
        // the encoder's result is handed over under its mutex, after this
        req.compose = [still, maxDim, region, stillRegion, numbers](const QImage &img) {
            const QJsonObject was = StillGallery::levels(still, stillRegion), now = StillGallery::levels(img, region);
            *numbers = QJsonObject{{S("still"), was}, {S("current"), now}, {S("difference"), StillGallery::difference(was, now)}};
            return StillGallery::sideBySide(still, img, maxDim);
        };
        m_grabber->grab(req, [numbers, id, done](const QJsonObject &r) {
            if (!r.value(S("ok")).toBool()) { done(r); return; }
            const QJsonObject f = r.value(S("frames")).toArray().at(0).toObject();
            QJsonObject out{{S("ok"), true}, {S("stillId"), id}, {S("levels"), *numbers},
                            {S("time_s"), f.value(S("time_s"))}, {S("time_tc"), f.value(S("time_tc"))}, {S("frame"), f.value(S("frame"))},
                            {S("width"), f.value(S("width"))}, {S("height"), f.value(S("height"))},
                            {S("previewScale"), r.value(S("previewScale"))}, {S("revision"), r.value(S("revision"))},
                            {S("revisionChanged"), r.value(S("revisionChanged"))},
                            {S("playheadRestored"), r.value(S("playheadRestored"))}, {S("_content"), r.value(S("_content"))}};
            done(out);
        });
    }, 30000);

    registerTool(loadSpec(S("apply_still")), Mode::Exclusive, [this, unknown, noProject](const QJsonObject &a, const CallContext &c) {
        if (const QJsonObject e = noProject(); !e.isEmpty()) return e;
        const QString id = a.value(S("stillId")).toString();
        const QJsonObject still = m_gallery->entry(id);
        if (still.isEmpty()) return unknown(id);
        if (!still.value(S("grade")).isObject())
            return err(S("invalid_argument"), S("Still %1 has no grade: its clip was not graded when it was taken.").arg(id));
        const QString label = a.value(S("label")).toString();
        return m_edit->setClipsGrade(strList(a.value(S("clipIds"))), still.value(S("grade")).toObject(),
                                     label.isEmpty() ? S("Apply grade of still \"%1\"").arg(still.value(S("name")).toString()) : label,
                                     editContext(c));
    });

    registerTool(loadSpec(S("delete_still")), Mode::Exclusive, [this, unknown, noProject](const QJsonObject &a, const CallContext &) {
        if (const QJsonObject e = noProject(); !e.isEmpty()) return e;
        const QString id = a.value(S("stillId")).toString();
        if (!m_gallery->remove(id)) return unknown(id);
        return QJsonObject{{S("ok"), true}, {S("id"), id}};
    });
#undef S
}
