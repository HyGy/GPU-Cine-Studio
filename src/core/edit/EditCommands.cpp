#include "EditCommands.h"
#include "UndoStack.h"
#include "EffectParamInfo.h"
#include "core/ai/TimeFmt.h"

#include <QDateTime>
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
    // In-scene modal Popups / Dialogs (Qt Quick Controls: confirmations,
    // the track-delete popup, ...) block the user's input the same way.
    if (!openModalPopup().isEmpty()) return QStringLiteral("modal_popup_open");
    return {};
}

QString EditCommands::openModalPopup() const
{
    auto *item = qobject_cast<QQuickItem *>(m_panel.data());
    QQuickWindow *win = item ? item->window() : nullptr;
    if (!win || !win->contentItem()) return {};
    // An open Popup's item is reparented into the window's overlay layer
    // (a child item of the content item, class QQuickOverlay), and that
    // popup item's QObject parent is the QQuickPopup itself. Only the
    // overlay's direct children are looked at (a few items, not the whole
    // scene), no private headers.
    const QList<QQuickItem *> top = win->contentItem()->childItems();
    for (QQuickItem *ov : top) {
        if (!ov->inherits("QQuickOverlay")) continue;
        const QList<QQuickItem *> kids = ov->childItems();
        for (QQuickItem *pi : kids) {
            QObject *popup = pi->parent();
            if (!popup || !popup->inherits("QQuickPopup")) continue;
            if (!popup->property("modal").toBool() || !popup->property("visible").toBool()) continue;
            const QString name = popup->objectName();
            return name.isEmpty() ? QString::fromLatin1(popup->metaObject()->className()) : name;
        }
    }
    return {};
}

QObject *EditCommands::timelineEngine() const
{
    if (!m_panel) return nullptr;
    const QVariant v = m_panel->property("timelineEngine");
    if (v.userType() == qMetaTypeId<QJSValue>()) return v.value<QJSValue>().toQObject();
    return v.value<QObject *>();
}

QVariantMap EditCommands::effectParamRanges() const
{
    return EffectParamInfo::rangesForQml();
}

QVariantMap EditCommands::nonAnimatableParams() const
{
    return EffectParamInfo::nonAnimatableForQml();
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

// ---------------------------------------------------------------- add clip

namespace {

struct Occupied {
    QString clipId, trackId;
    qint64 start = 0, end = 0;   // frames, [start, end)
};

QJsonObject frameTimes(qint64 frame, double fps, const QString &base)
{
    return QJsonObject{{base + QStringLiteral("_s"), TimeFmt::secondsOfFrame(frame, fps)},
                       {base + QStringLiteral("_tc"), TimeFmt::timecodeOfFrame(frame, fps)},
                       {base + QStringLiteral("_frame"), double(frame)}};
}

} // namespace

QJsonObject EditCommands::addClip(const AddClipSpec &spec, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const double fps = spec.fps > 0 ? spec.fps : 30.0;
    const Snapshot before = snapshot();

    const QJsonObject mainTrack = before.track(spec.trackId);
    if (mainTrack.isEmpty())
        return error(QStringLiteral("not_found"), QStringLiteral("No track %1").arg(spec.trackId));
    const QString mainType = mainTrack.value(QStringLiteral("type")).toString();
    QJsonArray warnings;

    // Which tracks get a clip: the main one, plus the linked audio track for
    // video media that has audio (what the drop does).
    QString videoTrack = spec.trackId, audioTrack;   // audioTrack "" = no audio clip
    if (spec.isTitle) {
        if (mainType != QLatin1String("video"))
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("A title goes on a video track; %1 is an audio track.").arg(spec.trackId));
    } else if (mainType == QLatin1String("audio")) {
        if (spec.hasVideo)
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("%1 is an audio track but the media has a picture; use a video track (its audio "
                                        "part follows on the matching audio track).").arg(spec.trackId));
        if (!spec.audioTrackId.isEmpty())
            warnings.append(QStringLiteral("audioTrackId ignored: the media is audio only and goes on trackId."));
    } else {
        if (!spec.hasVideo)
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("The media is audio only; use an audio track, not %1.").arg(spec.trackId));
        if (spec.hasAudio) {
            QString at = spec.audioTrackId;
            if (at.isEmpty()) {
                // Same pairing as the drop (getCorrespondingAudioTrack), but
                // WITHOUT its "first audio track" fallback: never silently another track.
                if (spec.trackId.startsWith(QLatin1Char('V')))
                    at = QStringLiteral("A") + spec.trackId.mid(1);
                if (before.trackRow(at) < 0)
                    return error(QStringLiteral("invalid_argument"),
                                 QStringLiteral("The media has audio but there is no audio track %1 matching %2; give "
                                                "audioTrackId or add the track first.")
                                     .arg(at.isEmpty() ? QStringLiteral("(none)") : at, spec.trackId));
            }
            const QJsonObject atTrack = before.track(at);
            if (atTrack.isEmpty())
                return error(QStringLiteral("not_found"), QStringLiteral("No track %1").arg(at));
            if (atTrack.value(QStringLiteral("type")).toString() != QLatin1String("audio"))
                return error(QStringLiteral("invalid_argument"),
                             QStringLiteral("audioTrackId %1 is not an audio track.").arg(at));
            audioTrack = at;
        } else if (!spec.audioTrackId.isEmpty()) {
            warnings.append(QStringLiteral("audioTrackId ignored: the media has no audio."));
        }
    }

    QStringList involved{spec.trackId};
    if (!audioTrack.isEmpty()) involved << audioTrack;
    for (const QString &t : std::as_const(involved)) {
        if (before.track(t).value(QStringLiteral("locked")).toBool())
            return error(QStringLiteral("track_locked"), QStringLiteral("Track %1 is locked.").arg(t),
                         QJsonObject{{QStringLiteral("trackId"), t}});
    }
    if (spec.startFrame < 0 || spec.durationFrames < 1)
        return error(QStringLiteral("invalid_argument"), QStringLiteral("start must be >= 0 and the duration > 0."));

    // Empty space only: nothing on any involved track may overlap [start, end).
    const qint64 s = spec.startFrame, e = spec.startFrame + spec.durationFrames;
    QList<Occupied> occ;
    for (const QJsonValue &v : before.clips) {
        const QJsonObject c = v.toObject();
        const QString tid = c.value(QStringLiteral("trackId")).toString();
        if (!involved.contains(tid)) continue;
        Occupied o;
        o.clipId = c.value(QStringLiteral("clipId")).toString();
        o.trackId = tid;
        o.start = TimeFmt::frameOf(c.value(QStringLiteral("startTime")).toDouble(), fps);
        o.end = o.start + std::max<qint64>(1, TimeFmt::frameOf(c.value(QStringLiteral("durationSeconds")).toDouble(), fps));
        occ.append(o);
    }
    std::sort(occ.begin(), occ.end(), [](const Occupied &a, const Occupied &b) { return a.start < b.start; });
    QJsonArray conflictIds, conflicts;
    for (const Occupied &o : std::as_const(occ)) {
        if (o.start < e && o.end > s) {
            conflictIds.append(o.clipId);
            QJsonObject c{{QStringLiteral("clipId"), o.clipId}, {QStringLiteral("trackId"), o.trackId}};
            const QJsonObject st = frameTimes(o.start, fps, QStringLiteral("start")), en = frameTimes(o.end, fps, QStringLiteral("end"));
            for (auto it = st.begin(); it != st.end(); ++it) c.insert(it.key(), it.value());
            for (auto it = en.begin(); it != en.end(); ++it) c.insert(it.key(), it.value());
            conflicts.append(c);
        }
    }
    if (!conflictIds.isEmpty()) {
        // First free gap at/after the requested start (on all involved
        // tracks), and the earliest start where the whole clip fits.
        qint64 gapStart = s;
        for (const Occupied &o : std::as_const(occ))
            if (o.start <= gapStart && o.end > gapStart) gapStart = o.end;   // sorted by start: chains forward
        qint64 gapEnd = -1;   // -1 = open ended
        for (const Occupied &o : std::as_const(occ))
            if (o.start >= gapStart) { gapEnd = o.start; break; }
        qint64 cursor = s;
        for (const Occupied &o : std::as_const(occ)) {
            if (o.end <= cursor) continue;
            if (o.start >= cursor + spec.durationFrames) break;
            cursor = std::max(cursor, o.end);
        }
        QJsonObject gap = frameTimes(gapStart, fps, QStringLiteral("start"));
        if (gapEnd >= 0) {
            const QJsonObject en = frameTimes(gapEnd, fps, QStringLiteral("end"));
            for (auto it = en.begin(); it != en.end(); ++it) gap.insert(it.key(), it.value());
            gap.insert(QStringLiteral("length_s"), TimeFmt::secondsOfFrame(gapEnd - gapStart, fps));
        } else {
            gap.insert(QStringLiteral("end_s"), QJsonValue(QJsonValue::Null));
            gap.insert(QStringLiteral("length_s"), QJsonValue(QJsonValue::Null));
        }
        QJsonObject details{{QStringLiteral("clipIds"), conflictIds},
                            {QStringLiteral("conflicts"), conflicts},
                            {QStringLiteral("tracks"), QJsonArray::fromStringList(involved)},
                            {QStringLiteral("freeGap"), gap},
                            {QStringLiteral("nextFitStart"), frameTimes(cursor, fps, QStringLiteral("start"))}};
        return error(QStringLiteral("overlap"),
                     QStringLiteral("The space is not empty: %1 overlap(s) on %2. add_clip only places into empty "
                                    "space; use details.nextFitStart, or free the space first.")
                         .arg(conflictIds.size()).arg(involved.join(QLatin1Char('/'))),
                     details);
    }

    QVariantMap o;
    o.insert(QStringLiteral("sourceItemId"), spec.binItemId);
    o.insert(QStringLiteral("itemName"), spec.itemName);
    o.insert(QStringLiteral("itemPath"), spec.itemPath);
    o.insert(QStringLiteral("clipKind"), spec.isTitle ? QStringLiteral("title") : QString());
    o.insert(QStringLiteral("titleParams"), spec.titleParams);
    o.insert(QStringLiteral("videoTrackId"), videoTrack);
    o.insert(QStringLiteral("audioTrackId"), audioTrack);
    o.insert(QStringLiteral("startTime"), TimeFmt::secondsOfFrame(spec.startFrame, fps));
    o.insert(QStringLiteral("durationSeconds"), double(spec.durationFrames) / fps);
    o.insert(QStringLiteral("sourceOffset"), TimeFmt::secondsOfFrame(spec.inPointFrame, fps));
    o.insert(QStringLiteral("hasAudio"), spec.hasAudio);
    o.insert(QStringLiteral("hasVideo"), spec.hasVideo);
    QVariant ret;
    QJsonObject res = run("placeBinClip", {o}, ctx, before, &ret);
    if (!res.value(QStringLiteral("ok")).toBool()) return res;
    const QVariantMap rm = plain(ret).toMap();
    res.insert(QStringLiteral("videoClipId"), rm.value(QStringLiteral("videoClipId")).toString());
    res.insert(QStringLiteral("audioClipId"), rm.value(QStringLiteral("audioClipId")).toString());
    res.insert(QStringLiteral("audioTrackId"), rm.value(QStringLiteral("audioClipId")).toString().isEmpty()
                                                    ? QString() : (mainType == QLatin1String("audio") ? spec.trackId : audioTrack));
    QJsonArray w = res.value(QStringLiteral("warnings")).toArray();
    for (const QJsonValue &x : std::as_const(warnings)) w.append(x);
    res.insert(QStringLiteral("warnings"), w);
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

QJsonObject EditCommands::undoHistory(int limit) const
{
    UndoStack *us = undoStack();
    if (!us) return error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    auto tail = [limit](const QVariantList &l) {
        QJsonArray out;
        const int from = qMax(0, int(l.size()) - limit);
        for (int i = from; i < l.size(); ++i) {
            QJsonObject e = QJsonObject::fromVariantMap(l.at(i).toMap());
            const qint64 ts = qint64(e.value(QStringLiteral("ts")).toDouble());
            e.insert(QStringLiteral("time"), QDateTime::fromMSecsSinceEpoch(ts).toString(Qt::ISODateWithMs));
            out.append(e);
        }
        return out;
    };
    const QVariantList u = us->undoEntries();
    const QVariantList r = us->redoEntries();
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("revision"), double(us->revision())},
        {QStringLiteral("canUndo"), us->undoCount() > 0},
        {QStringLiteral("canRedo"), us->redoCount() > 0},
        {QStringLiteral("nextUndo"), us->undoCount() > 0 ? QJsonValue(us->undoLabel()) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("nextRedo"), us->redoCount() > 0 ? QJsonValue(us->redoLabel()) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("undoTotal"), int(u.size())},
        {QStringLiteral("redoTotal"), int(r.size())},
        {QStringLiteral("undo"), tail(u)},
        {QStringLiteral("redo"), tail(r)},
    };
}

// ---------------------------------------------------------------- playhead

qint64 EditCommands::playheadMs() const
{
    QObject *eng = timelineEngine();
    return eng ? eng->property("position").toLongLong() : -1;
}

bool EditCommands::seekInFlight() const
{
    QObject *eng = timelineEngine();
    bool seeking = false;
    if (eng) QMetaObject::invokeMethod(eng, "isSeeking", Qt::DirectConnection, Q_RETURN_ARG(bool, seeking));
    return seeking;
}

QJsonObject EditCommands::setPlayhead(double seconds)
{
    const QString reason = busyReason();
    if (reason == QLatin1String("no_timeline") || reason == QLatin1String("no_project"))
        return error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    // Moving the playhead changes no project data: only a project still
    // loading or a timeline being restored is in the way.
    if (reason == QLatin1String("project_loading") || reason == QLatin1String("undo_restore_in_progress"))
        return error(QStringLiteral("busy"), QStringLiteral("The timeline is busy (%1); try again shortly.").arg(reason),
                     QJsonObject{{QStringLiteral("reason"), reason}, {QStringLiteral("retryAfterMs"), 250}});
    QObject *eng = timelineEngine();
    if (!eng) return error(QStringLiteral("no_project"), QStringLiteral("No timeline engine."));
    // Round UP to the millisecond (not to nearest): at 23.976/29.97/59.94 the
    // start of frame n is fractional in ms, and rounding down would land one
    // ms inside the PREVIOUS frame. `seconds` is the frame start (the tools
    // snap it to the grid); the epsilon keeps exact-ms starts (25 fps ...) put.
    const qint64 ms = qint64(std::ceil(std::max(0.0, seconds) * 1000.0 - 1e-6));
    // TimelineEngine::seek(qint64, bool fast = false): accurate seek, sets
    // the playhead at once, the frame follows when the seek lands. It never
    // changes the play state.
    if (!QMetaObject::invokeMethod(eng, "seek", Qt::DirectConnection, Q_ARG(qint64, ms), Q_ARG(bool, false)))
        return error(QStringLiteral("engine_error"), QStringLiteral("TimelineEngine.seek could not be called"));
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("requested_ms"), double(ms)},
        {QStringLiteral("position_ms"), double(eng->property("position").toLongLong())},
        {QStringLiteral("playing"), eng->property("playing").toBool()},
    };
}

// ---------------------------------------------------------------- keyframes

namespace {

struct Kf {
    double t = 0;   // clip media time (s)
    double v = 0;
};

QList<Kf> parseKf(const QJsonValue &v)
{
    QList<Kf> out;
    for (const QJsonValue &k : v.toObject().value(QStringLiteral("kf")).toArray()) {
        const QJsonObject o = k.toObject();
        out.append(Kf{o.value(QStringLiteral("t")).toDouble(), o.value(QStringLiteral("v")).toDouble()});
    }
    std::sort(out.begin(), out.end(), [](const Kf &a, const Kf &b) { return a.t < b.t; });
    return out;
}

bool isAnimated(const QJsonValue &v)
{
    return v.isObject() && v.toObject().contains(QStringLiteral("kf"));
}

QJsonObject effectOf(const QJsonObject &clip, const QString &effectId)
{
    for (const QJsonValue &v : effectsOf(clip))
        if (v.toObject().value(QStringLiteral("id")).toString() == effectId) return v.toObject();
    return {};
}

// Timing of one clip on the timeline (all seconds).
struct ClipTime {
    double start = 0, dur = 0, src = 0;
    double fps = 30;
    qint64 startFrame() const { return TimeFmt::frameOf(start, fps); }
    qint64 endFrame() const { return TimeFmt::frameOf(start + dur, fps); }
    double timelineOf(double mediaT) const { return start + (mediaT - src); }
    double mediaOf(double timelineT) const { return src + (timelineT - start); }
    qint64 frameOfMedia(double mediaT) const { return TimeFmt::frameOf(timelineOf(mediaT), fps); }
};

ClipTime clipTime(const QJsonObject &c, double fps)
{
    ClipTime ct;
    ct.start = c.value(QStringLiteral("startTime")).toDouble();
    ct.dur = c.value(QStringLiteral("durationSeconds")).toDouble();
    ct.src = c.value(QStringLiteral("sourceOffset")).toDouble();
    ct.fps = fps > 0 ? fps : 30;
    return ct;
}

QJsonObject pointJson(const Kf &k, const ClipTime &ct, bool volume)
{
    const double tl = ct.timelineOf(k.t);
    const qint64 frame = TimeFmt::frameOf(tl, ct.fps);
    QJsonObject o{
        {QStringLiteral("time_s"), tl},
        {QStringLiteral("time_tc"), TimeFmt::timecodeOfFrame(frame, ct.fps)},
        {QStringLiteral("frame"), double(frame)},
        {QStringLiteral("offset_s"), tl - ct.start},
        {QStringLiteral("mediaTime_s"), k.t},
        {QStringLiteral("value"), k.v},
    };
    if (volume)
        o.insert(QStringLiteral("value_db"), k.v > 0 ? QJsonValue(20.0 * std::log10(k.v)) : QJsonValue(QJsonValue::Null));
    return o;
}

QString fpsText(double fps)
{
    return QString::number(fps, 'g', 10);
}

QJsonObject clipRangeJson(const ClipTime &ct)
{
    return QJsonObject{
        {QStringLiteral("start_s"), ct.start},
        {QStringLiteral("end_s"), ct.start + ct.dur},
        {QStringLiteral("start_tc"), TimeFmt::timecodeOfFrame(ct.startFrame(), ct.fps)},
        {QStringLiteral("end_tc"), TimeFmt::timecodeOfFrame(ct.endFrame(), ct.fps)},
        {QStringLiteral("startFrame"), double(ct.startFrame())},
        {QStringLiteral("endFrame"), double(ct.endFrame())},
        {QStringLiteral("sourceIn_s"), ct.src},
    };
}

QString keyTimeText(const EditCommands::KeyTime &t, const ClipTime &ct)
{
    if (t.isOffset) return QStringLiteral("offset_s %1").arg(t.offsetSec);
    return QStringLiteral("%1 s (%2, frame %3)")
        .arg(TimeFmt::secondsOfFrame(t.frame, ct.fps))
        .arg(TimeFmt::timecodeOfFrame(t.frame, ct.fps))
        .arg(t.frame);
}

} // namespace

QJsonObject EditCommands::keyframeTarget(const Snapshot &s, const QString &clipId, const QString &effectId,
                                         const QString &param, QJsonObject *clip, QJsonObject *effect) const
{
    *clip = s.clip(clipId);
    if (clip->isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    *effect = effectOf(*clip, effectId);
    if (effect->isEmpty()) {
        QStringList ids;
        for (const QJsonValue &v : effectsOf(*clip))
            ids << QStringLiteral("%1 (%2)").arg(v.toObject().value(QStringLiteral("id")).toString(),
                                               v.toObject().value(QStringLiteral("type")).toString());
        return error(QStringLiteral("not_found"),
                     QStringLiteral("Clip %1 has no effect %2 (its effects: %3). Effect ids come from get_clip.")
                         .arg(clipId, effectId, ids.isEmpty() ? QStringLiteral("none") : ids.join(QStringLiteral(", "))));
    }
    if (param.isEmpty()) return {};
    const QString type = effect->value(QStringLiteral("type")).toString();
    const EffectParamInfo::Info *info = EffectParamInfo::find(type, param);
    if (!info || !info->animatable) {
        QStringList ok;
        const QJsonObject pi = EffectParamInfo::paramInfoJson(type);
        for (auto it = pi.begin(); it != pi.end(); ++it)
            if (it.value().toObject().value(QStringLiteral("animatable")).toBool()) ok << it.key();
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("%1 of a %2 effect cannot be keyframed (keyframable: %3).")
                         .arg(param, type, ok.isEmpty() ? QStringLiteral("none") : ok.join(QStringLiteral(", "))));
    }
    return {};
}

QJsonObject EditCommands::listKeyframes(const QString &clipId, const QString &effectId, const QString &param,
                                        double fps) const
{
    QJsonObject g = guard();
    if (!g.isEmpty() && g.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString()
                            == QLatin1String("no_project"))
        return g;
    const Snapshot s = snapshot();
    QJsonObject clip, effect;
    QJsonObject e = keyframeTarget(s, clipId, effectId, QString(), &clip, &effect);
    if (!e.isEmpty()) return e;
    const QString type = effect.value(QStringLiteral("type")).toString();
    const ClipTime ct = clipTime(clip, fps);
    const QJsonObject params = effect.value(QStringLiteral("params")).toObject();
    const QJsonObject info = EffectParamInfo::paramInfoJson(type);

    QStringList names;
    if (!param.isEmpty()) {
        if (!params.contains(param) && !info.contains(param))
            return error(QStringLiteral("not_found"),
                         QStringLiteral("Effect %1 (%2) has no parameter %3 (it has: %4).")
                             .arg(effectId, type, param, params.keys().join(QStringLiteral(", "))));
        names << param;
    } else {
        for (auto it = params.begin(); it != params.end(); ++it)
            if (it.value().isDouble() || isAnimated(it.value())) names << it.key();
    }
    QJsonArray out;
    for (const QString &n : std::as_const(names)) {
        const QJsonValue v = params.value(n);
        QJsonObject p{{QStringLiteral("param"), n}, {QStringLiteral("animated"), isAnimated(v)}};
        if (info.contains(n)) p.insert(QStringLiteral("range"), info.value(n));
        QJsonArray kfs;
        if (isAnimated(v)) {
            for (const Kf &k : parseKf(v)) kfs.append(pointJson(k, ct, type == QLatin1String("volume")));
            p.insert(QStringLiteral("staticValue"), QJsonValue::Null);
        } else {
            p.insert(QStringLiteral("staticValue"), v.isUndefined() ? QJsonValue(QJsonValue::Null) : v);
        }
        p.insert(QStringLiteral("keyframes"), kfs);
        out.append(p);
    }
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("revision"), double(revision())},
        {QStringLiteral("clipId"), clipId},
        {QStringLiteral("effectId"), effectId},
        {QStringLiteral("effectType"), type},
        {QStringLiteral("fps"), fps},
        {QStringLiteral("fpsText"), fpsText(fps)},
        {QStringLiteral("interpolation"), QStringLiteral("linear")},
        {QStringLiteral("clip"), clipRangeJson(ct)},
        {QStringLiteral("params"), out},
    };
}

QJsonObject EditCommands::writeParamValue(const QString &clipId, const QString &effectId, const QString &param,
                                          const QJsonValue &value, const QString &label, const EditContext &ctx,
                                          const Snapshot &before)
{
    // TimelinePanel.setClipEffectParams(): begin + setClipEffects + commit,
    // the same call the keyframe editor (EffectKeyframeEditor.qml) makes;
    // the engine applies a keyframe/param change in place
    // (TimelineEngine::tryApplyLiveEffectChanges), no rebuild.
    QVariant ret;
    QJsonObject res = run("setClipEffectParams",
                          {clipId, effectId, QJsonObject{{param, value}}.toVariantMap(), label}, ctx, before, &ret);
    if (res.value(QStringLiteral("ok")).toBool() && !plain(ret).toBool())
        return error(QStringLiteral("not_found"), QStringLiteral("Clip %1 has no effect %2").arg(clipId, effectId));
    return res;
}

QJsonObject EditCommands::setKeyframes(const QString &clipId, const QString &effectId, const QString &param,
                                       const QList<KeyPoint> &points, bool replace, double fps,
                                       const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (points.isEmpty()) return error(QStringLiteral("invalid_argument"), QStringLiteral("keyframes is empty."));
    const Snapshot before = snapshot();
    QJsonObject clip, effect;
    QJsonObject e = keyframeTarget(before, clipId, effectId, param, &clip, &effect);
    if (!e.isEmpty()) return e;
    const QString type = effect.value(QStringLiteral("type")).toString();
    const EffectParamInfo::Info *info = EffectParamInfo::find(type, param);
    const ClipTime ct = clipTime(clip, fps);
    const QJsonValue current = effect.value(QStringLiteral("params")).toObject().value(param);

    // Resolve + validate every new point (timeline frame grid).
    QList<QPair<qint64, double>> wanted;   // frame, value
    for (int i = 0; i < points.size(); ++i) {
        const KeyPoint &p = points.at(i);
        const qint64 frame = p.time.isOffset ? TimeFmt::frameOf(ct.start + p.time.offsetSec, fps) : p.time.frame;
        if (p.time.isOffset && p.time.offsetSec < 0)
            return error(QStringLiteral("invalid_argument"), QStringLiteral("keyframes[%1].offset_s must be >= 0").arg(i));
        if (frame < ct.startFrame() || frame > ct.endFrame())
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("keyframes[%1] at %2 is outside clip %3, which spans %4 .. %5 s (%6 .. %7, "
                                        "frames %8 .. %9 at %10 fps). Keyframe times are TIMELINE times unless "
                                        "given as offset_s.")
                             .arg(i).arg(keyTimeText(p.time, ct), clipId)
                             .arg(ct.start).arg(ct.start + ct.dur)
                             .arg(TimeFmt::timecodeOfFrame(ct.startFrame(), fps), TimeFmt::timecodeOfFrame(ct.endFrame(), fps))
                             .arg(ct.startFrame()).arg(ct.endFrame()).arg(fpsText(fps)),
                         QJsonObject{{QStringLiteral("clip"), clipRangeJson(ct)}});
        if (!std::isfinite(p.value) || p.value < info->from || p.value > info->to)
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("keyframes[%1].value %2 is outside %3.%4's range %5 .. %6 (%7).")
                             .arg(i).arg(p.value).arg(type, param).arg(info->from).arg(info->to)
                             .arg(QString::fromUtf8(info->unit)));
        for (const auto &w : std::as_const(wanted))
            if (w.first == frame)
                return error(QStringLiteral("invalid_argument"),
                             QStringLiteral("Two keyframes at the same frame %1 (%2).")
                                 .arg(frame).arg(TimeFmt::timecodeOfFrame(frame, fps)));
        wanted.append({frame, p.value});
    }

    QList<Kf> list = (isAnimated(current) && !replace) ? parseKf(current) : QList<Kf>();
    QJsonArray setOut;
    for (const auto &w : std::as_const(wanted)) {
        const double tl = TimeFmt::secondsOfFrame(w.first, fps);
        const Kf k{ct.mediaOf(tl), w.second};
        bool updated = false;
        for (Kf &x : list) {
            if (ct.frameOfMedia(x.t) == w.first) {   // same frame: update (the editor's "Move keyframe")
                x = k;
                updated = true;
                break;
            }
        }
        if (!updated) list.append(k);
        QJsonObject pj = pointJson(k, ct, type == QLatin1String("volume"));
        pj.insert(QStringLiteral("action"), updated ? QStringLiteral("updated") : QStringLiteral("added"));
        setOut.append(pj);
    }
    std::sort(list.begin(), list.end(), [](const Kf &a, const Kf &b) { return a.t < b.t; });
    QJsonArray kfArr;
    for (const Kf &k : std::as_const(list))
        kfArr.append(QJsonObject{{QStringLiteral("t"), k.t}, {QStringLiteral("v"), k.v}});
    const QJsonValue newValue = QJsonObject{{QStringLiteral("kf"), kfArr}};

    QJsonObject res;
    if (newValue == current) {
        res = QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("applied"), false},
                          {QStringLiteral("revision"), double(revision())}, {QStringLiteral("warnings"), QJsonArray()}};
    } else {
        res = writeParamValue(clipId, effectId, param, newValue, QStringLiteral("Set %1 keyframes").arg(param), ctx, before);
        if (!res.value(QStringLiteral("ok")).toBool()) return res;
    }
    res.insert(QStringLiteral("set"), setOut);
    const QJsonObject after = listKeyframes(clipId, effectId, param, fps);
    res.insert(QStringLiteral("keyframes"),
               after.value(QStringLiteral("params")).toArray().first().toObject().value(QStringLiteral("keyframes")));
    res.insert(QStringLiteral("clip"), clipRangeJson(ct));
    res.insert(QStringLiteral("fps"), fps);
    return res;
}

QJsonObject EditCommands::removeKeyframes(const QString &clipId, const QString &effectId, const QString &param,
                                          const QList<KeyTime> &times, bool all, std::optional<double> staticValue,
                                          double fps, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (all == !times.isEmpty())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("Give exactly one of times or all:true."));
    const Snapshot before = snapshot();
    QJsonObject clip, effect;
    QJsonObject e = keyframeTarget(before, clipId, effectId, param, &clip, &effect);
    if (!e.isEmpty()) return e;
    const QString type = effect.value(QStringLiteral("type")).toString();
    const EffectParamInfo::Info *info = EffectParamInfo::find(type, param);
    const ClipTime ct = clipTime(clip, fps);
    const QJsonValue current = effect.value(QStringLiteral("params")).toObject().value(param);
    if (!isAnimated(current))
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("%1 of effect %2 has no keyframes (static value %3).")
                         .arg(param, effectId, QString::number(current.toDouble())));
    const QList<Kf> old = parseKf(current);
    QList<Kf> list = old;
    QJsonArray removed;
    if (all) {
        for (const Kf &k : old) removed.append(pointJson(k, ct, type == QLatin1String("volume")));
        list.clear();
    } else {
        for (int i = 0; i < times.size(); ++i) {
            const KeyTime &t = times.at(i);
            const qint64 frame = t.isOffset ? TimeFmt::frameOf(ct.start + t.offsetSec, fps) : t.frame;
            int idx = -1;
            for (int j = 0; j < list.size(); ++j)
                if (ct.frameOfMedia(list.at(j).t) == frame) { idx = j; break; }
            if (idx < 0) {
                QStringList have;
                for (const Kf &k : old) {
                    const qint64 f = ct.frameOfMedia(k.t);
                    have << QStringLiteral("%1 s (%2)").arg(ct.timelineOf(k.t)).arg(TimeFmt::timecodeOfFrame(f, fps));
                }
                return error(QStringLiteral("not_found"),
                             QStringLiteral("times[%1]: no %2 keyframe at %3 (keyframes are at: %4).")
                                 .arg(i).arg(param, keyTimeText(t, ct), have.join(QStringLiteral(", "))));
            }
            removed.append(pointJson(list.at(idx), ct, type == QLatin1String("volume")));
            list.removeAt(idx);
        }
    }
    QJsonValue newValue;
    QString label;
    if (list.isEmpty()) {
        const double v = staticValue.value_or(old.first().v);
        if (!std::isfinite(v) || v < info->from || v > info->to)
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("staticValue %1 is outside %2.%3's range %4 .. %5 (%6).")
                             .arg(v).arg(type, param).arg(info->from).arg(info->to).arg(QString::fromUtf8(info->unit)));
        newValue = v;
        label = QStringLiteral("Remove %1 animation").arg(param);
    } else {
        QJsonArray kfArr;
        for (const Kf &k : std::as_const(list))
            kfArr.append(QJsonObject{{QStringLiteral("t"), k.t}, {QStringLiteral("v"), k.v}});
        newValue = QJsonObject{{QStringLiteral("kf"), kfArr}};
        label = QStringLiteral("Remove %1 keyframes").arg(param);
    }
    QJsonObject res = writeParamValue(clipId, effectId, param, newValue, label, ctx, before);
    if (!res.value(QStringLiteral("ok")).toBool()) return res;
    res.insert(QStringLiteral("removedKeyframes"), removed);
    const QJsonObject after = listKeyframes(clipId, effectId, param, fps);
    const QJsonObject p = after.value(QStringLiteral("params")).toArray().first().toObject();
    res.insert(QStringLiteral("keyframes"), p.value(QStringLiteral("keyframes")));
    res.insert(QStringLiteral("animated"), p.value(QStringLiteral("animated")));
    res.insert(QStringLiteral("staticValue"), p.value(QStringLiteral("staticValue")));
    res.insert(QStringLiteral("fps"), fps);
    return res;
}
