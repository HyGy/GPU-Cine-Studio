#include "EditCommands.h"
#include "UndoStack.h"

#include <QDebug>
#include <QGuiApplication>
#include <QJSValue>
#include <QJsonDocument>
#include <QMetaObject>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QWindow>

#include <algorithm>
#include <cmath>

namespace {

// Sets the UndoStack's commit attribution for the duration of one call.
class AttributionScope {
public:
    AttributionScope(UndoStack *stack, const EditContext &ctx) : m_stack(stack) {
        if (m_stack) m_stack->setAttribution(ctx.source, ctx.clientName);
    }
    ~AttributionScope() {
        if (m_stack) m_stack->setAttribution(QStringLiteral("user"), QString());
    }
private:
    UndoStack *m_stack;
};

QJsonObject keyed(const QJsonArray &arr, const QString &key, QStringList *order)
{
    QJsonObject out;
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        const QString id = o.value(key).toString();
        out.insert(id, o);
        if (order) order->append(id);
    }
    return out;
}

// created / removed / changed ids of one array (clips or tracks).
void diffArrays(const QJsonArray &before, const QJsonArray &after, const QString &key,
                QJsonArray *created, QJsonArray *removed, QJsonArray *changed)
{
    QStringList beforeOrder, afterOrder;
    const QJsonObject b = keyed(before, key, &beforeOrder);
    const QJsonObject a = keyed(after, key, &afterOrder);
    for (const QString &id : afterOrder) {
        if (!b.contains(id)) created->append(id);
        else if (b.value(id) != a.value(id)) changed->append(id);
    }
    for (const QString &id : beforeOrder) {
        if (!a.contains(id)) removed->append(id);
    }
}

QJsonArray effectsOf(const QJsonObject &clip)
{
    const QString raw = clip.value(QStringLiteral("effects")).toString();
    if (raw.isEmpty()) return {};
    return QJsonDocument::fromJson(raw.toUtf8()).array();
}

bool hasEffect(const QJsonObject &clip, const QString &effectId)
{
    for (const QJsonValue &v : effectsOf(clip)) {
        if (v.toObject().value(QStringLiteral("id")).toString() == effectId) return true;
    }
    return false;
}

QVariant toVariant(const QStringList &l) { return QVariant(l); }

} // namespace

EditCommands::EditCommands(QObject *parent)
    : QObject(parent)
{
}

void EditCommands::attachTimeline(QObject *timelinePanel, QObject *workspace)
{
    if (m_panel) disconnect(m_panel, &QObject::destroyed, this, &EditCommands::attachedChanged);
    m_panel = timelinePanel;
    m_workspace = workspace;
    // A destroyed panel (workspace unloaded) detaches itself (QPointer).
    if (timelinePanel) connect(timelinePanel, &QObject::destroyed, this, &EditCommands::attachedChanged);
    emit attachedChanged();
}

UndoStack *EditCommands::undoStack() const
{
    if (!m_panel) return nullptr;
    return qobject_cast<UndoStack *>(m_panel->property("undoHistory").value<QObject *>());
}

qint64 EditCommands::revision() const
{
    UndoStack *us = undoStack();
    return us ? us->revision() : 0;
}

QVariant EditCommands::plain(const QVariant &v)
{
    if (v.userType() == qMetaTypeId<QJSValue>()) return v.value<QJSValue>().toVariant();
    return v;
}

bool EditCommands::invoke(const char *fn, QVariant *ret, const QVariantList &args) const
{
    if (!m_panel) return false;
    QVariant dummy;
    QVariant &r = ret ? *ret : dummy;
    QObject *p = m_panel.data();
    bool ok = false;
    switch (args.size()) {
    case 0:
        ok = QMetaObject::invokeMethod(p, fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r));
        break;
    case 1:
        ok = QMetaObject::invokeMethod(p, fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r),
                                       Q_ARG(QVariant, args[0]));
        break;
    case 2:
        ok = QMetaObject::invokeMethod(p, fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r),
                                       Q_ARG(QVariant, args[0]), Q_ARG(QVariant, args[1]));
        break;
    case 3:
        ok = QMetaObject::invokeMethod(p, fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r),
                                       Q_ARG(QVariant, args[0]), Q_ARG(QVariant, args[1]),
                                       Q_ARG(QVariant, args[2]));
        break;
    case 4:
        ok = QMetaObject::invokeMethod(p, fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r),
                                       Q_ARG(QVariant, args[0]), Q_ARG(QVariant, args[1]),
                                       Q_ARG(QVariant, args[2]), Q_ARG(QVariant, args[3]));
        break;
    default:
        break;
    }
    // A QML function is only found with its exact declared argument count.
    if (!ok) qWarning() << "EditCommands: invoking TimelinePanel." << fn << "with" << args.size() << "args failed";
    return ok;
}

EditCommands::Snapshot EditCommands::snapshot() const
{
    Snapshot s;
    QVariant r;
    if (!invoke("serializeTimelineState", &r, {})) return s;
    s.raw = plain(r).toString();
    const QJsonObject o = QJsonDocument::fromJson(s.raw.toUtf8()).object();
    s.tracks = o.value(QStringLiteral("tracks")).toArray();
    s.clips = o.value(QStringLiteral("clips")).toArray();
    return s;
}

int EditCommands::Snapshot::trackRow(const QString &trackId) const
{
    for (int i = 0; i < tracks.size(); ++i) {
        if (tracks[i].toObject().value(QStringLiteral("trackId")).toString() == trackId) return i;
    }
    return -1;
}

QJsonObject EditCommands::Snapshot::track(const QString &trackId) const
{
    const int i = trackRow(trackId);
    return i < 0 ? QJsonObject() : tracks[i].toObject();
}

QJsonObject EditCommands::Snapshot::clip(const QString &clipId) const
{
    for (const QJsonValue &v : clips) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("clipId")).toString() == clipId) return o;
    }
    return {};
}

QJsonObject EditCommands::timelineState() const
{
    const Snapshot s = snapshot();
    return QJsonObject{{QStringLiteral("tracks"), s.tracks}, {QStringLiteral("clips"), s.clips}};
}

void EditCommands::setEffectCatalog(const QVariant &categories)
{
    m_effectCatalog = QJsonArray::fromVariantList(plain(categories).toList());
}

QJsonObject EditCommands::error(const QString &code, const QString &message, const QJsonObject &details)
{
    QJsonObject e{{QStringLiteral("code"), code}, {QStringLiteral("message"), message}};
    if (!details.isEmpty()) e.insert(QStringLiteral("details"), details);
    return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), e}};
}

QString EditCommands::busyReason() const
{
    if (!m_panel) return QStringLiteral("no_timeline");
    QObject *p = m_panel.data();

    if (auto *item = qobject_cast<QQuickItem *>(p)) {
        if (QQuickWindow *win = item->window()) {
            const QVariant open = win->property("isProjectOpen");
            if (open.isValid() && !open.toBool()) return QStringLiteral("no_project");
            if (QQmlContext *ctx = qmlContext(win)) {
                QObject *ld = ctx->objectForName(QStringLiteral("loadingDialog"));
                if (ld && ld->property("visible").toBool()) return QStringLiteral("project_loading");
            }
        }
    }
    if (p->property("undoDepth").toInt() > 0) return QStringLiteral("edit_in_progress");
    if (p->property("undoRestoreInProgress").toBool()) return QStringLiteral("undo_restore_in_progress");
    const QVariant drag = plain(p->property("activeDragItem"));
    if (drag.isValid() && !drag.isNull() && drag.value<QObject *>() != nullptr)
        return QStringLiteral("drag_in_progress");
    if (!p->property("trimActiveClipId").toString().isEmpty()) return QStringLiteral("trim_in_progress");
    if (p->property("windowAdditiveOnly").toBool()) return QStringLiteral("gesture_in_progress");
    // Application-modal top-level dialogs (delete-track confirmation,
    // split-blocked notice, file dialogs, ...). In-scene Popups are not
    // visible from here.
    if (QGuiApplication::modalWindow()) return QStringLiteral("modal_dialog_open");
    return {};
}

QJsonObject EditCommands::guard() const
{
    const QString reason = busyReason();
    if (reason.isEmpty()) return {};
    if (reason == QLatin1String("no_timeline") || reason == QLatin1String("no_project"))
        return error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    return error(QStringLiteral("busy"),
                 QStringLiteral("The timeline is busy (%1); try again shortly.").arg(reason),
                 QJsonObject{{QStringLiteral("reason"), reason}, {QStringLiteral("retryAfterMs"), 250}});
}

QJsonObject EditCommands::run(const char *fn, const QVariantList &args, const EditContext &ctx,
                              const Snapshot &before, QVariant *ret)
{
    UndoStack *us = undoStack();
    const qint64 commitBefore = us ? us->lastCommitRevision() : -1;
    const QString noticeBefore = m_panel->property("lastNotice").toString();

    QVariant r;
    bool ok;
    {
        AttributionScope scope(us, ctx);
        ok = invoke(fn, &r, args);
    }
    if (!ok) {
        return error(QStringLiteral("engine_error"),
                     QStringLiteral("TimelinePanel.%1 could not be called").arg(QLatin1String(fn)));
    }
    if (ret) *ret = r;

    const Snapshot after = snapshot();
    QJsonArray cc, cr, cch, tc, tr, tch;
    diffArrays(before.clips, after.clips, QStringLiteral("clipId"), &cc, &cr, &cch);
    diffArrays(before.tracks, after.tracks, QStringLiteral("trackId"), &tc, &tr, &tch);

    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    const bool applied = before.raw != after.raw;
    res.insert(QStringLiteral("applied"), applied);
    res.insert(QStringLiteral("revision"), double(us ? us->revision() : 0));
    if (us && us->lastCommitRevision() != commitBefore)
        res.insert(QStringLiteral("undoLabel"), us->undoLabel());
    res.insert(QStringLiteral("created"), QJsonObject{{QStringLiteral("clips"), cc}, {QStringLiteral("tracks"), tc}});
    res.insert(QStringLiteral("removed"), QJsonObject{{QStringLiteral("clips"), cr}, {QStringLiteral("tracks"), tr}});
    res.insert(QStringLiteral("changed"), QJsonObject{{QStringLiteral("clips"), cch}, {QStringLiteral("tracks"), tch}});
    QJsonArray warnings;
    const QString noticeAfter = m_panel ? m_panel->property("lastNotice").toString() : QString();
    if (noticeAfter != noticeBefore && !noticeAfter.isEmpty()) warnings.append(noticeAfter);
    res.insert(QStringLiteral("warnings"), warnings);

    if (applied) emit edited(res, ctx.source, ctx.clientName);
    return res;
}

// ---------------------------------------------------------------- effects

QJsonObject EditCommands::setClipEffects(const QString &clipId, const QJsonArray &effects,
                                         const QString &label, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    if (before.clip(clipId).isEmpty())
        return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    QSet<QString> ids;
    for (const QJsonValue &v : effects) {
        const QJsonObject e = v.toObject();
        if (!v.isObject() || e.value(QStringLiteral("type")).toString().isEmpty())
            return error(QStringLiteral("invalid_argument"), QStringLiteral("Every effect needs a type."));
        const QString id = e.value(QStringLiteral("id")).toString();
        if (!id.isEmpty() && ids.contains(id))
            return error(QStringLiteral("invalid_argument"), QStringLiteral("Duplicate effect id %1").arg(id));
        ids.insert(id);
    }
    return run("writeClipEffects", {clipId, effects.toVariantList(), label}, ctx, before);
}

QJsonObject EditCommands::addEffect(const QStringList &clipIds, const QJsonObject &preset,
                                    const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (clipIds.isEmpty())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("clipIds is empty."));
    const QString type = preset.value(QStringLiteral("type")).toString();
    if (type.isEmpty())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("The effect needs a type."));
    const Snapshot before = snapshot();
    for (const QString &id : clipIds) {
        if (before.clip(id).isEmpty())
            return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(id));
    }
    QJsonObject p = preset;
    if (p.value(QStringLiteral("name")).toString().isEmpty()) p.insert(QStringLiteral("name"), type);
    if (!p.value(QStringLiteral("params")).isObject()) p.insert(QStringLiteral("params"), QJsonObject());
    QJsonObject res = run("applyPresetToClips", {p.toVariantMap(), toVariant(clipIds)}, ctx, before);
    if (res.value(QStringLiteral("ok")).toBool() && !res.value(QStringLiteral("applied")).toBool()) {
        QJsonArray w = res.value(QStringLiteral("warnings")).toArray();
        w.append(QStringLiteral("No clip matched the effect's media type; nothing was added."));
        res.insert(QStringLiteral("warnings"), w);
    }
    return res;
}

QJsonObject EditCommands::setEffectParams(const QString &clipId, const QString &effectId,
                                          const QJsonObject &params, const QString &label,
                                          const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    const QJsonObject clip = before.clip(clipId);
    if (clip.isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    if (!hasEffect(clip, effectId))
        return error(QStringLiteral("not_found"), QStringLiteral("Clip %1 has no effect %2").arg(clipId, effectId));
    if (params.isEmpty())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("params is empty."));
    return run("setClipEffectParams", {clipId, effectId, params.toVariantMap(), label}, ctx, before);
}

QJsonObject EditCommands::setEffectEnabled(const QString &clipId, const QString &effectId, bool enabled,
                                           const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    const QJsonObject clip = before.clip(clipId);
    if (clip.isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    if (!hasEffect(clip, effectId))
        return error(QStringLiteral("not_found"), QStringLiteral("Clip %1 has no effect %2").arg(clipId, effectId));
    return run("setClipEffectEnabled", {clipId, effectId, enabled}, ctx, before);
}

QJsonObject EditCommands::removeEffect(const QString &clipId, const QString &effectId, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    const QJsonObject clip = before.clip(clipId);
    if (clip.isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    if (!hasEffect(clip, effectId))
        return error(QStringLiteral("not_found"), QStringLiteral("Clip %1 has no effect %2").arg(clipId, effectId));
    return run("removeClipEffect", {clipId, effectId}, ctx, before);
}

// ---------------------------------------------------------------- clips

QJsonObject EditCommands::deleteClips(const QStringList &clipIds, std::optional<bool> ripple,
                                      std::optional<bool> rippleAllTracks, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (clipIds.isEmpty())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("clipIds is empty."));
    const Snapshot before = snapshot();
    for (const QString &id : clipIds) {
        if (before.clip(id).isEmpty())
            return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(id));
    }
    QVariantMap opts;
    if (ripple) opts.insert(QStringLiteral("ripple"), *ripple);
    if (rippleAllTracks) opts.insert(QStringLiteral("rippleAllTracks"), *rippleAllTracks);
    QVariant ret;
    QJsonObject res = run("deleteClipsById", {toVariant(clipIds), true, opts}, ctx, before, &ret);
    if (res.value(QStringLiteral("ok")).toBool())
        res.insert(QStringLiteral("deleted"), plain(ret).toBool());
    return res;
}

QJsonObject EditCommands::splitClips(double atSeconds, const QStringList &clipIds, const QString &trackId,
                                     bool allTracks, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const int selectors = (clipIds.isEmpty() ? 0 : 1) + (trackId.isEmpty() ? 0 : 1) + (allTracks ? 1 : 0);
    if (selectors != 1)
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("Give exactly one of clipIds, trackId or allTracks."));
    if (!std::isfinite(atSeconds))
        return error(QStringLiteral("invalid_argument"), QStringLiteral("at_s is not a number."));
    const Snapshot before = snapshot();
    for (const QString &id : clipIds) {
        if (before.clip(id).isEmpty())
            return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(id));
    }
    if (!trackId.isEmpty() && before.trackRow(trackId) < 0)
        return error(QStringLiteral("not_found"), QStringLiteral("No track %1").arg(trackId));

    QVariantMap opts;
    if (allTracks) opts.insert(QStringLiteral("allTracks"), true);
    else if (!trackId.isEmpty()) opts.insert(QStringLiteral("trackId"), trackId);
    else opts.insert(QStringLiteral("clipIds"), clipIds);
    QVariant tv;
    if (!invoke("cutTargetsFor", &tv, {atSeconds < 0 ? -1.0 : atSeconds, opts}))
        return error(QStringLiteral("engine_error"), QStringLiteral("TimelinePanel.cutTargetsFor could not be called"));
    const QJSValue targets = tv.value<QJSValue>();
    const double t = targets.property(QStringLiteral("t")).toNumber();
    const QString locked = targets.property(QStringLiteral("lockedTrackId")).toString();
    const QString blocked = targets.property(QStringLiteral("blockedClipId")).toString();
    const QJSValue list = targets.property(QStringLiteral("targets"));
    const int n = list.property(QStringLiteral("length")).toInt();
    if (!locked.isEmpty())
        return error(QStringLiteral("track_locked"), QStringLiteral("Track %1 is locked.").arg(locked));
    if (n == 0)
        return error(QStringLiteral("not_found"), QStringLiteral("No clip to split at %1 s.").arg(t));
    if (!blocked.isEmpty())
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("%1 s is inside the transition of clip %2 - remove the transition first.")
                         .arg(t).arg(blocked),
                     QJsonObject{{QStringLiteral("clipId"), blocked}});

    QVariant ret;
    QJsonObject res = run("splitClipTargets", {QVariant::fromValue(list), t, true, QVariant()},
                          ctx, before, &ret);   // keepFades undefined, as S passes it
    if (res.value(QStringLiteral("ok")).toBool()) {
        res.insert(QStringLiteral("at_s"), t);
        res.insert(QStringLiteral("fragments"), QJsonValue::fromVariant(plain(ret)));
    }
    return res;
}

QJsonObject EditCommands::trimToPlayhead(const QString &side, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (side != QLatin1String("start") && side != QLatin1String("end"))
        return error(QStringLiteral("invalid_argument"), QStringLiteral("side must be \"start\" or \"end\"."));
    const Snapshot before = snapshot();
    QVariant tv;
    if (!invoke("cutTargetsFor", &tv,
                {-1.0, QVariantMap{{QStringLiteral("viewState"), true}, {QStringLiteral("skipLocked"), true}}}))
        return error(QStringLiteral("engine_error"), QStringLiteral("TimelinePanel.cutTargetsFor could not be called"));
    const QJSValue targets = tv.value<QJSValue>();
    const double t = targets.property(QStringLiteral("t")).toNumber();
    const QString locked = targets.property(QStringLiteral("lockedTrackId")).toString();
    const QString blocked = targets.property(QStringLiteral("blockedClipId")).toString();
    const int n = targets.property(QStringLiteral("targets")).property(QStringLiteral("length")).toInt();
    if (n == 0 && !locked.isEmpty())
        return error(QStringLiteral("track_locked"), QStringLiteral("Track %1 is locked.").arg(locked));
    if (n == 0)
        return error(QStringLiteral("not_found"), QStringLiteral("No clip to trim at the playhead (%1 s).").arg(t));
    if (!blocked.isEmpty())
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("The playhead (%1 s) is inside the transition of clip %2.").arg(t).arg(blocked),
                     QJsonObject{{QStringLiteral("clipId"), blocked}});
    QJsonObject res = run("trimToPlayhead", {side == QLatin1String("start")}, ctx, before);
    if (res.value(QStringLiteral("ok")).toBool()) res.insert(QStringLiteral("at_s"), t);
    return res;
}

// ---------------------------------------------------------------- tracks

QJsonObject EditCommands::addTrack(const QString &type, const QString &name, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const QString t = type.toLower();
    QString typeStr;
    if (t == QLatin1String("video")) typeStr = QStringLiteral("Video");
    else if (t == QLatin1String("audio")) typeStr = QStringLiteral("Audio");
    else if (t == QLatin1String("av")) typeStr = QStringLiteral("AV");
    else return error(QStringLiteral("invalid_argument"), QStringLiteral("type must be video, audio or av."));
    const Snapshot before = snapshot();
    QVariant ret;
    QJsonObject res = run("addTrack", {typeStr, name}, ctx, before, &ret);
    if (res.value(QStringLiteral("ok")).toBool())
        res.insert(QStringLiteral("trackIds"), QJsonValue::fromVariant(plain(ret)));
    return res;
}

QJsonObject EditCommands::deleteTracks(const QStringList &trackIds, bool includeLinked, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (trackIds.isEmpty())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("trackIds is empty."));
    const Snapshot before = snapshot();
    QSet<QString> set;
    for (const QString &id : trackIds) {
        if (before.trackRow(id) < 0)
            return error(QStringLiteral("not_found"), QStringLiteral("No track %1").arg(id));
        set.insert(id);
        if (includeLinked) {
            QVariant r;
            if (!invoke("linkedTrackClosure", &r, {id}))
                return error(QStringLiteral("engine_error"), QStringLiteral("linkedTrackClosure failed"));
            for (const QVariant &v : plain(r).toList()) set.insert(v.toString());
        }
    }
    // Row order, as the "- Del" dialog passes them (the undo label lists them).
    QStringList ids(set.begin(), set.end());
    std::sort(ids.begin(), ids.end(), [&before](const QString &a, const QString &b) {
        return before.trackRow(a) < before.trackRow(b);
    });
    QJsonObject res = run("deleteTracks", {toVariant(ids), trackIds.first()}, ctx, before);
    if (res.value(QStringLiteral("ok")).toBool())
        res.insert(QStringLiteral("trackIds"), QJsonArray::fromStringList(ids));
    return res;
}

QJsonObject EditCommands::setTrackProperty(const QString &trackId, const QString &property,
                                           const QJsonValue &value, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    const int row = before.trackRow(trackId);
    if (row < 0) return error(QStringLiteral("not_found"), QStringLiteral("No track %1").arg(trackId));
    const QString type = before.track(trackId).value(QStringLiteral("type")).toString();

    auto needType = [&](const QString &want) -> QJsonObject {
        if (type == want) return {};
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("%1 applies to %2 tracks only; %3 is a %4 track.")
                         .arg(property, want, trackId, type));
    };
    auto needNumber = [&]() -> QJsonObject {
        if (value.isDouble() && std::isfinite(value.toDouble())) return {};
        return error(QStringLiteral("invalid_argument"), QStringLiteral("%1 must be a number.").arg(property));
    };
    auto needBool = [&]() -> QJsonObject {
        if (value.isBool()) return {};
        return error(QStringLiteral("invalid_argument"), QStringLiteral("%1 must be true or false.").arg(property));
    };

    const char *fn = nullptr;
    QVariantList args{row};
    QJsonObject e;
    if (property == QLatin1String("volume")) {
        if (!(e = needType(QStringLiteral("audio"))).isEmpty() || !(e = needNumber()).isEmpty()) return e;
        fn = "setTrackVolume"; args << value.toDouble() << false;
    } else if (property == QLatin1String("pan")) {
        if (!(e = needType(QStringLiteral("audio"))).isEmpty() || !(e = needNumber()).isEmpty()) return e;
        fn = "setTrackPan"; args << value.toDouble() << false;
    } else if (property == QLatin1String("muted")) {
        if (!(e = needType(QStringLiteral("audio"))).isEmpty() || !(e = needBool()).isEmpty()) return e;
        fn = "setTrackMuted"; args << value.toBool();
    } else if (property == QLatin1String("solo")) {
        if (!(e = needType(QStringLiteral("audio"))).isEmpty() || !(e = needBool()).isEmpty()) return e;
        fn = "setTrackSolo"; args << value.toBool();
    } else if (property == QLatin1String("hidden")) {
        if (!(e = needType(QStringLiteral("video"))).isEmpty() || !(e = needBool()).isEmpty()) return e;
        fn = "setTrackHidden"; args << value.toBool();
    } else {
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("Unknown track property %1 (volume, pan, muted, solo, hidden).").arg(property));
    }
    return run(fn, args, ctx, before);
}

// ---------------------------------------------------------------- history

QJsonObject EditCommands::historyStep(bool isUndo, const QString &expectLabel, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    UndoStack *us = undoStack();
    if (!us) return error(QStringLiteral("no_project"), QStringLiteral("No timeline is open."));
    const int count = isUndo ? us->undoCount() : us->redoCount();
    if (count == 0)
        return error(QStringLiteral("invalid_argument"),
                     isUndo ? QStringLiteral("Nothing to undo.") : QStringLiteral("Nothing to redo."));
    const QString label = isUndo ? us->undoLabel() : us->redoLabel();
    if (!expectLabel.isEmpty() && expectLabel != label)
        return error(QStringLiteral("conflict"),
                     QStringLiteral("The %1 step is \"%2\", not \"%3\".")
                         .arg(isUndo ? QStringLiteral("undo") : QStringLiteral("redo"), label, expectLabel),
                     QJsonObject{{QStringLiteral("expected"), expectLabel}, {QStringLiteral("actual"), label}});
    const Snapshot before = snapshot();
    QJsonObject res = run(isUndo ? "undo" : "redo", {}, ctx, before);
    if (res.value(QStringLiteral("ok")).toBool())
        res.insert(isUndo ? QStringLiteral("undone") : QStringLiteral("redone"), label);
    return res;
}

QJsonObject EditCommands::undo(const QString &expectLabel, const EditContext &ctx)
{
    return historyStep(true, expectLabel, ctx);
}

QJsonObject EditCommands::redo(const QString &expectLabel, const EditContext &ctx)
{
    return historyStep(false, expectLabel, ctx);
}
