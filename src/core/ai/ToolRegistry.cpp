#include "ToolRegistry.h"
#include "SchemaCheck.h"
#include "TimeFmt.h"
#include "core/FrameRate.h"
#include "core/ProjectSettings.h"
#include "FrameGrabber.h"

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

QString fpsText(double fps)
{
    return QString::number(fps, 'g', 10);
}

// ---- time arguments ------------------------------------------------------
//
// One time = exactly one of <base>_s (seconds, number), <base>_tc ("HH:MM:SS:FF"
// at the project fps, non-drop) or <base>_frame (integer). Snapped to the
// frame grid: frame = round(s * fps), seconds = frame / fps.
struct TimeArg {
    bool given = false;
    qint64 frame = 0;
    double seconds = 0;
    QString form;              // "s" | "tc" | "frame"
    double requestedSeconds = 0;
    bool snapped = false;
};

// prefix: for messages ("keyframes[2]."). Returns an error result or {}.
QJsonObject resolveTime(const QJsonObject &a, const QString &base, double fps, TimeArg *out,
                        const QString &prefix = QString())
{
    const QString ks = base + QStringLiteral("_s"), ktc = base + QStringLiteral("_tc"),
                  kf = base + QStringLiteral("_frame");
    const int n = (a.contains(ks) ? 1 : 0) + (a.contains(ktc) ? 1 : 0) + (a.contains(kf) ? 1 : 0);
    *out = TimeArg();
    if (n == 0) return {};
    if (n > 1)
        return invalid(QStringLiteral("Give only one of %1%2, %1%3 or %1%4 (they are alternative forms of the same time).")
                           .arg(prefix, ks, ktc, kf));
    out->given = true;
    if (a.contains(ks)) {
        const double s = a.value(ks).toDouble();
        if (!std::isfinite(s) || s < 0) return invalid(QStringLiteral("%1%2 must be >= 0").arg(prefix, ks));
        out->form = QStringLiteral("s");
        out->requestedSeconds = s;
        out->frame = TimeFmt::frameOf(s, fps);
    } else if (a.contains(ktc)) {
        QString e;
        if (!TimeFmt::parseTimecode(a.value(ktc).toString(), fps, &out->frame, &e))
            return invalid(QStringLiteral("%1%2: %3. Timecodes are HH:MM:SS:FF at the project frame rate (%4 fps; "
                                          "get_project / get_status report it).")
                               .arg(prefix, ktc, e, fpsText(fps)));
        out->form = QStringLiteral("tc");
    } else {
        out->frame = qint64(a.value(kf).toDouble());
        out->form = QStringLiteral("frame");
    }
    out->seconds = TimeFmt::secondsOfFrame(out->frame, fps);
    if (out->form != QLatin1String("s")) out->requestedSeconds = out->seconds;
    out->snapped = std::fabs(out->requestedSeconds - out->seconds) > 1e-9;
    return {};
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
    t.async(p.args, p.ctx, [self, finished, id, exclusive, userDone](const QJsonObject &r) {
        if (*finished) return;
        *finished = true;
        if (!self) return;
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
        static const QStringList props = {S("volume"), S("pan"), S("muted"), S("solo"), S("hidden")};
        QString prop;
        for (const QString &p : props) {
            if (!a.contains(p)) continue;
            if (!prop.isEmpty())
                return invalid(S("set_track takes exactly one property per call (got %1 and %2); make one call each.")
                                   .arg(prop, p));
            prop = p;
        }
        if (prop.isEmpty()) return invalid(S("One of volume, pan, muted, solo, hidden is required."));
        return m_edit->setTrackProperty(a.value(S("trackId")).toString(), prop, a.value(prop), editContext(c));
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
