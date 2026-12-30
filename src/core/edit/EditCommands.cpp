#include "EditCommands.h"

#include <cmath>
#include <functional>
#include "UndoStack.h"
#include "EffectParamInfo.h"
#include "core/ai/TimeFmt.h"
#include "core/ai/ToolRegistry.h"
#include "core/ClipEffects.h"
#include "core/GradeKeys.h"
#include "core/TrackBetween.h"

#include <QDateTime>
#include <QDebug>
#include <QGuiApplication>
#include <QJSValue>
#include <QJsonDocument>
#include <QHash>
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

// The clip's effect LIST: its grade entry (Colour tab, ClipEffects.h) is
// left out - effect ids/indexes of the MCP tools address the list only, and
// copyEffectsFromClipId copies the list only.
QJsonArray effectsOf(const QJsonObject &clip)
{
    const QString raw = clip.value(QStringLiteral("effects")).toString();
    if (raw.isEmpty()) return {};
    return ClipEffects::listEffects(QJsonDocument::fromJson(raw.toUtf8()).array());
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

QObject *EditCommands::timelineStore() const
{
    if (!m_workspace) return nullptr;
    return m_workspace->property("timelineStore").value<QObject *>();
}

namespace {

// The TimelineStore's *Json() functions return a JSON string with the MCP
// result shape {ok:true, ...} or {ok:false, code, message}. Parse it and
// convert the failure shape to the standard {ok:false, error:{code,message}}.
QJsonObject storeResult(const QVariant &raw)
{
    QString s;
    if (raw.userType() == qMetaTypeId<QJSValue>()) s = raw.value<QJSValue>().toString();
    else s = raw.toString();
    if (s.isEmpty())
        return EditCommands::error(QStringLiteral("engine_error"), QStringLiteral("Timeline store not available."));
    const QJsonObject o = QJsonDocument::fromJson(s.toUtf8()).object();
    if (!o.value(QStringLiteral("ok")).toBool()) {
        return EditCommands::error(o.value(QStringLiteral("code")).toString(QStringLiteral("invalid_argument")),
                                   o.value(QStringLiteral("message")).toString(QStringLiteral("Timeline operation failed.")));
    }
    QJsonObject out = o;
    out.remove(QStringLiteral("code"));
    out.remove(QStringLiteral("message"));
    return out;
}

QJsonObject storeResult(const QObject *store, const char *fn, const QVariantList &args)
{
    if (!store) return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    QVariant r;
    switch (args.size()) {
    case 0:
        if (QMetaObject::invokeMethod(const_cast<QObject *>(store), fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r)))
            return storeResult(r);
        break;
    case 1:
        if (QMetaObject::invokeMethod(const_cast<QObject *>(store), fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r),
                                      Q_ARG(QVariant, args[0])))
            return storeResult(r);
        break;
    case 2:
        if (QMetaObject::invokeMethod(const_cast<QObject *>(store), fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r),
                                      Q_ARG(QVariant, args[0]), Q_ARG(QVariant, args[1])))
            return storeResult(r);
        break;
    case 3:
        if (QMetaObject::invokeMethod(const_cast<QObject *>(store), fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r),
                                      Q_ARG(QVariant, args[0]), Q_ARG(QVariant, args[1]), Q_ARG(QVariant, args[2])))
            return storeResult(r);
        break;
    default:
        break;
    }
    return EditCommands::error(QStringLiteral("engine_error"), QStringLiteral("Timeline store call failed."));
}

} // namespace

QJsonObject EditCommands::listTimelines() const
{
    QObject *store = timelineStore();
    if (!store) return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    return storeResult(store, "listTimelinesJson", {});
}

QJsonObject EditCommands::switchTimeline(const QString &timelineId)
{
    QObject *store = timelineStore();
    if (!store) return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    return storeResult(store, "switchTimelineJson", {timelineId});
}

QJsonObject EditCommands::createTimeline(const QString &name, const QString &duplicateOf, const QJsonObject &options)
{
    QObject *store = timelineStore();
    if (!store) return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    const QString opts = QString::fromUtf8(QJsonDocument(options).toJson(QJsonDocument::Compact));
    return storeResult(store, "createTimelineJson", {name, duplicateOf, opts});
}

QJsonObject EditCommands::setTimelineSettings(const QString &timelineId, const QJsonObject &args, const EditContext &ctx)
{
    QObject *store = timelineStore();
    if (!store) return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    const QString a = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
    AttributionScope attribution(undoStack(), ctx);
    return storeResult(store, "setTimelineSettingsJson", {timelineId, a});
}

QJsonObject EditCommands::renameTimeline(const QString &timelineId, const QString &name)
{
    QObject *store = timelineStore();
    if (!store) return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    return storeResult(store, "renameTimelineJson", {timelineId, name});
}

QJsonObject EditCommands::deleteTimeline(const QString &timelineId)
{
    QObject *store = timelineStore();
    if (!store) return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    return storeResult(store, "deleteTimelineJson", {timelineId});
}

QJsonObject EditCommands::nestedPlacement(const QString &timelineId) const
{
    return storeResult(timelineStore(), "nestedPlacementJson", {timelineId});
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
    s.grade = o.value(QStringLiteral("timelineGrade")).toArray();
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

QJsonObject EditCommands::Snapshot::graded(const QString &clipId) const
{
    if (clipId != QLatin1String(ClipEffects::kTimelineGradeId)) return clip(clipId);
    double end = 0;
    for (const QJsonValue &v : clips)
        end = qMax(end, v.toObject().value(QStringLiteral("startTime")).toDouble() + v.toObject().value(QStringLiteral("durationSeconds")).toDouble());
    return {{QStringLiteral("clipId"), clipId}, {QStringLiteral("hasVideo"), true}, {QStringLiteral("startTime"), 0.0},
            {QStringLiteral("durationSeconds"), end}, {QStringLiteral("sourceOffset"), 0.0},
            {QStringLiteral("effects"), QString::fromUtf8(QJsonDocument(grade).toJson(QJsonDocument::Compact))}};
}

QJsonObject EditCommands::timelineState() const
{
    const Snapshot s = snapshot();
    return QJsonObject{{QStringLiteral("tracks"), s.tracks}, {QStringLiteral("clips"), s.clips}, {QStringLiteral("timelineGrade"), s.grade}};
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
// track_locked for the first of `clipIds` that may not be edited: its own track
// is locked, or its linked partner's (a pair is never edited on one half only).
QJsonObject EditCommands::lockedError(const Snapshot &s, const QStringList &clipIds)
{
    for (const QString &id : clipIds) {
        const QJsonObject c = s.clip(id);
        if (c.isEmpty()) continue;   // not_found is the caller's to say
        QString track = c.value(QStringLiteral("trackId")).toString();
        if (!s.track(track).value(QStringLiteral("locked")).toBool()) {
            if (!c.value(QStringLiteral("isLinked")).toBool()) continue;
            track = s.clip(c.value(QStringLiteral("linkedClipId")).toString()).value(QStringLiteral("trackId")).toString();
            if (track.isEmpty() || !s.track(track).value(QStringLiteral("locked")).toBool()) continue;
        }
        return error(QStringLiteral("track_locked"), QStringLiteral("Track %1 is locked.").arg(track),
                     QJsonObject{{QStringLiteral("trackId"), track}, {QStringLiteral("clipId"), id}});
    }
    return {};
}


QJsonObject EditCommands::setClipEffects(const QString &clipId, const QJsonArray &effects,
                                         const QString &label, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    if (before.clip(clipId).isEmpty())
        return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    if (const QJsonObject l = lockedError(before, {clipId}); !l.isEmpty()) return l;
    const QJsonObject bad = checkEffectList(effects);
    if (!bad.isEmpty()) return bad;
    // The grade is the Colour tab's: the clip keeps its own, whatever the
    // list says (TimelinePanel.setClipEffects()).
    const bool gradeGiven = !ClipEffects::gradeOf(effects).isEmpty();
    QJsonObject res = run("writeClipEffects", {clipId, ClipEffects::listEffects(effects).toVariantList(), label},
                          ctx, before);
    if (gradeGiven && res.value(QStringLiteral("ok")).toBool()) {
        QJsonArray w = res.value(QStringLiteral("warnings")).toArray();
        w.append(QStringLiteral("The grade entry was not written: the clip keeps its own grade (the Colour tab edits it)."));
        res.insert(QStringLiteral("warnings"), w);
    }
    return res;
}

// Why the clip cannot have the between node of the grade, or ""
static QString noBetween(const QJsonObject &clip, const QJsonObject &grade)
{
    for (const QJsonValue &v : grade.value(QStringLiteral("nodes")).toArray()) {
        if (v.toObject().value(QStringLiteral("type")).toString() != QLatin1String("between")) continue;
        if (clip.value(QStringLiteral("clipId")).toString() == QLatin1String(ClipEffects::kTimelineGradeId) || clip.value(QStringLiteral("clipKind")).toString() == QLatin1String("title"))
            return QStringLiteral("A between node works on video clips only, not on a title or the whole timeline.");
        const QString over = v.toObject().value(QStringLiteral("params")).toObject().value(QStringLiteral("over")).toString(), own = clip.value(QStringLiteral("trackId")).toString();
        if (!over.isEmpty() && TrackBetween::trackNumber(over) <= TrackBetween::trackNumber(own))
            return QStringLiteral("over must be a video track above the clip, which is on %1.").arg(own);
    }
    return {};
}

QJsonObject EditCommands::setClipGrade(const QString &clipId, const QJsonValue &grade,
                                       const QString &label, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    const QJsonObject clip = before.graded(clipId);
    if (clip.isEmpty())
        return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    if (const QJsonObject l = lockedError(before, {clipId}); !l.isEmpty()) return l;
    if (clip.value(QStringLiteral("clipKind")).toString().isEmpty() && !clip.value(QStringLiteral("hasVideo")).toBool())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("Clip %1 has no video; only video and title clips take a grade.").arg(clipId));
    if (!grade.isNull() && !grade.isUndefined() && !grade.isObject())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("grade must be an object or null."));
    QVariant entry;            // invalid = remove
    QStringList notes;
    if (grade.isObject()) {
        QJsonObject e = grade.toObject();
        e.remove(QStringLiteral("id"));
        e.insert(QStringLiteral("id"), QStringLiteral("grade"));
        e.insert(QStringLiteral("type"), QStringLiteral("grade"));
        const QJsonObject bad = checkEffectList(QJsonArray{e});
        if (!bad.isEmpty()) return bad;
        if (const QString why = noBetween(before.graded(clipId), e); !why.isEmpty()) return error(QStringLiteral("invalid_argument"), why);
        if (!e.contains(QStringLiteral("enabled"))) e.insert(QStringLiteral("enabled"), true);
        QJsonArray nodes;
        for (const QJsonValue &nv : e.value(QStringLiteral("nodes")).toArray()) {
            QJsonObject n = nv.toObject();
            if (!n.contains(QStringLiteral("enabled"))) n.insert(QStringLiteral("enabled"), true);
            if (!n.contains(QStringLiteral("label"))) n.insert(QStringLiteral("label"), QString());
            if (!n.contains(QStringLiteral("params"))) n.insert(QStringLiteral("params"), QJsonObject());
            nodes.append(n);
        }
        e.insert(QStringLiteral("nodes"), nodes);
        if (e.value(QStringLiteral("links")).isArray()) {
            QJsonArray links;
            for (const QJsonValue &lv : e.value(QStringLiteral("links")).toArray()) {
                QJsonObject l = lv.toObject();
                if (!l.contains(QStringLiteral("port"))) l.insert(QStringLiteral("port"), 0);
                links.append(l);
            }
            e.insert(QStringLiteral("links"), links);
        } else {
            e.remove(QStringLiteral("links"));   // null = serial chain
        }
        for (const char *k : {"keyMixers", "keyLinks"})     // null / empty = none
            if (e.value(QLatin1String(k)).toArray().isEmpty()) e.remove(QLatin1String(k));
        if (nodes.isEmpty())
            notes << QStringLiteral("The grade had no nodes: it was removed (an empty grade is no grade).");
        else
            entry = e.toVariantMap();
    }
    QJsonObject res = run("setClipGrade", {clipId, entry, label.isEmpty() ? (entry.isValid() ? QStringLiteral("Edit grade") : QStringLiteral("Remove grade")) : label},
                          ctx, before);
    if (!notes.isEmpty() && res.value(QStringLiteral("ok")).toBool()) {
        QJsonArray w = res.value(QStringLiteral("warnings")).toArray();
        for (const QString &n : notes) w.append(n);
        res.insert(QStringLiteral("warnings"), w);
    }
    return res;
}

QJsonObject EditCommands::setClipsGrade(const QStringList &clipIds, const QJsonObject &grade,
                                        const QString &label, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    for (const QString &id : clipIds) {
        const QJsonObject clip = before.graded(id);
        if (clip.isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(id));
        if (clip.value(QStringLiteral("clipKind")).toString().isEmpty() && !clip.value(QStringLiteral("hasVideo")).toBool())
            return error(QStringLiteral("invalid_argument"), QStringLiteral("Clip %1 has no video; only video and title clips take a grade.").arg(id));
    }
    if (const QJsonObject l = lockedError(before, clipIds); !l.isEmpty()) return l;
    const QJsonObject bad = checkEffectList(QJsonArray{grade});
    if (!bad.isEmpty()) return bad;
    return run("setClipsGrade", {QVariant(clipIds), grade.toVariantMap(), label}, ctx, before);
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
    if (const QJsonObject l = lockedError(before, clipIds); !l.isEmpty()) return l;
    QJsonObject p = preset;
    if (p.value(QStringLiteral("name")).toString().isEmpty()) p.insert(QStringLiteral("name"), type);
    if (!p.value(QStringLiteral("params")).isObject()) p.insert(QStringLiteral("params"), QJsonObject());
    QJsonObject res = run("applyPresetToClips", {p.toVariantMap(), toVariant(clipIds)}, ctx, before);
    if (res.value(QStringLiteral("ok")).toBool() && res.value(QStringLiteral("applied")).toBool()) {
        // created.effects: the ids of the effects that were added (new ids in
        // the clips' stacks after the call).
        const Snapshot after = snapshot();
        QJsonArray created;
        for (const QString &cid : clipIds) {
            QSet<QString> had;
            for (const QJsonValue &v : effectsOf(before.clip(cid)))
                had.insert(v.toObject().value(QStringLiteral("id")).toString());
            for (const QJsonValue &v : effectsOf(after.clip(cid))) {
                const QJsonObject fx = v.toObject();
                const QString id = fx.value(QStringLiteral("id")).toString();
                if (had.contains(id)) continue;
                created.append(QJsonObject{{QStringLiteral("clipId"), cid}, {QStringLiteral("effectId"), id},
                                           {QStringLiteral("type"), fx.value(QStringLiteral("type")).toString()}});
            }
        }
        QJsonObject c = res.value(QStringLiteral("created")).toObject();
        c.insert(QStringLiteral("effects"), created);
        res.insert(QStringLiteral("created"), c);
    }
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
    if (const QJsonObject l = lockedError(before, {clipId}); !l.isEmpty()) return l;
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
    if (const QJsonObject l = lockedError(before, {clipId}); !l.isEmpty()) return l;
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
    if (const QJsonObject l = lockedError(before, {clipId}); !l.isEmpty()) return l;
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
    if (const QJsonObject l = lockedError(before, clipIds); !l.isEmpty()) return l;
    QVariantMap opts;
    if (ripple) opts.insert(QStringLiteral("ripple"), *ripple);
    if (rippleAllTracks) opts.insert(QStringLiteral("rippleAllTracks"), *rippleAllTracks);
    QVariant ret;
    QJsonObject res = run("deleteClipsById", {toVariant(clipIds), true, opts}, ctx, before, &ret);
    if (res.value(QStringLiteral("ok")).toBool())
        res.insert(QStringLiteral("deleted"), plain(ret).toBool());
    return res;
}

// ---------------------------------------------------------------- transitions

namespace {
bool isDissolve(const QString &type)
{
    return type.isEmpty() || type == QLatin1String("dissolve") || type == QLatin1String("crossfade");
}
// border and invert belong to wipes, wipes to video.
QJsonObject checkTransitionOptions(const QJsonObject &o, const QString &trackId, const QString &typeNow)
{
    const QString type = o.value(QStringLiteral("type")).toString(typeNow);
    if (!trackId.startsWith(QLatin1Char('V')) && !isDissolve(type))
        return EditCommands::error(QStringLiteral("invalid_argument"),
                                   QStringLiteral("%1 is an audio track: its transitions are always a crossfade.").arg(trackId));
    if (isDissolve(type) && (o.contains(QStringLiteral("border")) || o.contains(QStringLiteral("invert"))))
        return EditCommands::error(QStringLiteral("invalid_argument"),
                                   QStringLiteral("border and invert are for wipes; this is a dissolve. Give a wipe as type."));
    return {};
}
// "dissolve" and "crossfade" are the same picture; an audio track says crossfade.
QJsonObject cleanOptions(QJsonObject o, const QString &trackId, const QString &typeNow)
{
    const QString key = QStringLiteral("type");
    if (o.contains(key) && isDissolve(o.value(key).toString())) {
        if (!typeNow.isEmpty() && isDissolve(typeNow)) o.remove(key);
        else o.insert(key, trackId.startsWith(QLatin1Char('V')) ? QStringLiteral("dissolve") : QStringLiteral("crossfade"));
    }
    return o;
}
} // namespace

// The refusal of the timeline as an error; else + the transition and what moved.
QJsonObject EditCommands::transitionResult(QJsonObject res, const Snapshot &before, const QString &clipId)
{
    if (!res.value(QStringLiteral("ok")).toBool()) return res;
    const QString notice = res.value(QStringLiteral("warnings")).toArray().at(0).toString();
    if (!res.value(QStringLiteral("applied")).toBool() && notice.startsWith(QLatin1String("Cannot")))
        return error(QStringLiteral("invalid_argument"), notice, QJsonObject{{QStringLiteral("reason"), QStringLiteral("refused")}});

    const double fps = ToolRegistry::projectFps();
    const auto time = [fps](QJsonObject *o, const QString &name, double t) {
        o->insert(name + QStringLiteral("_s"), TimeFmt::round6(t));
        o->insert(name + QStringLiteral("_tc"), TimeFmt::timecode(t, fps));
        o->insert(name + QStringLiteral("_frame"), double(TimeFmt::frameOf(t, fps)));
    };
    const Snapshot after = snapshot();
    const auto one = [&](const QJsonObject &a) {
        QJsonObject t{{QStringLiteral("transitionId"), a.value(QStringLiteral("clipId"))}, {QStringLiteral("trackId"), a.value(QStringLiteral("trackId"))},
                      {QStringLiteral("fromClipId"), a.value(QStringLiteral("clipId"))}, {QStringLiteral("toClipId"), a.value(QStringLiteral("transitionOriginalBId"))},
                      {QStringLiteral("type"), a.value(QStringLiteral("transitionType"))}};
        if (!isDissolve(a.value(QStringLiteral("transitionType")).toString())) {
            t.insert(QStringLiteral("border"), a.value(QStringLiteral("transitionBorder")).toInt());
            t.insert(QStringLiteral("invert"), a.value(QStringLiteral("transitionInvert")).toBool());
        }
        const double end = a.value(QStringLiteral("startTime")).toDouble() + a.value(QStringLiteral("durationSeconds")).toDouble();
        const double d = a.value(QStringLiteral("transitionDuration")).toDouble();
        time(&t, QStringLiteral("start"), end - d);
        time(&t, QStringLiteral("end"), end);
        t.insert(QStringLiteral("duration_s"), TimeFmt::round6(d));
        t.insert(QStringLiteral("duration_frames"), double(TimeFmt::frameOf(d, fps)));
        return t;
    };
    const QJsonObject a = after.clip(clipId);
    if (a.value(QStringLiteral("hasTransition")).toBool()) {
        res.insert(QStringLiteral("transition"), one(a));
        // the one of the linked sound / picture
        const QString b = after.clip(a.value(QStringLiteral("transitionOriginalBId")).toString()).value(QStringLiteral("linkedClipId")).toString();
        for (const QJsonValue &v : after.clips)
            if (!b.isEmpty() && v.toObject().value(QStringLiteral("hasTransition")).toBool()
                && v.toObject().value(QStringLiteral("transitionOriginalBId")).toString() == b)
                res.insert(QStringLiteral("linkedTransition"), one(v.toObject()));
    }
    QJsonArray moved;
    for (const QJsonValue &v : after.clips) {
        const QJsonObject c = v.toObject();
        const double was = before.clip(c.value(QStringLiteral("clipId")).toString()).value(QStringLiteral("startTime")).toDouble();
        const double is = c.value(QStringLiteral("startTime")).toDouble();
        if (std::fabs(is - was) < 1e-6) continue;
        QJsonObject m{{QStringLiteral("clipId"), c.value(QStringLiteral("clipId"))}, {QStringLiteral("trackId"), c.value(QStringLiteral("trackId"))}};
        time(&m, QStringLiteral("oldStart"), was);
        time(&m, QStringLiteral("start"), is);
        moved.append(m);
    }
    res.insert(QStringLiteral("moved"), moved);
    res.insert(QStringLiteral("ripple"), !m_panel->property("rippleEditEnabled").toBool() ? QStringLiteral("off")
                                         : m_panel->property("rippleAllTracks").toBool()  ? QStringLiteral("all")
                                                                                          : QStringLiteral("track"));
    res.insert(QStringLiteral("fps"), fps);
    return res;
}

QJsonObject EditCommands::addTransition(const QString &clipId, const QString &toClipId, const QJsonObject &o, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    const QJsonObject a = before.clip(clipId);
    if (a.isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    if (!toClipId.isEmpty() && before.clip(toClipId).isEmpty())
        return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(toClipId));
    if (a.value(QStringLiteral("hasTransition")).toBool())
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("Clip %1 already has a transition at its end (set_transition changes it).").arg(clipId));
    const QString track = a.value(QStringLiteral("trackId")).toString();
    const double end = a.value(QStringLiteral("startTime")).toDouble() + a.value(QStringLiteral("durationSeconds")).toDouble();
    QString next, later;       // the neighbour (as applyTransition() finds it) / the next clip after a gap
    double gap = 1e300;
    for (const QJsonValue &v : before.clips) {
        const QJsonObject c = v.toObject();
        const QString id = c.value(QStringLiteral("clipId")).toString();
        if (c.value(QStringLiteral("trackId")).toString() != track || id == clipId) continue;
        const double off = c.value(QStringLiteral("startTime")).toDouble() - end;
        if (std::fabs(off) < 0.1) { if (next.isEmpty()) next = id; }
        else if (off > 0 && off < gap) { gap = off; later = id; }
    }
    if (next.isEmpty())
        return error(QStringLiteral("invalid_argument"),
                     later.isEmpty() ? QStringLiteral("No clip follows %1 on %2: a transition needs two clips that touch.").arg(clipId, track)
                                     : QStringLiteral("%1 does not touch the next clip %2 on %3: there is a gap of %4 s. A transition needs two clips that touch.")
                                           .arg(clipId, later, track).arg(TimeFmt::round6(gap)),
                     QJsonObject{{QStringLiteral("reason"), QStringLiteral("no_neighbour")}});
    if (!toClipId.isEmpty() && toClipId != next)
        return error(QStringLiteral("invalid_argument"), QStringLiteral("The clip after %1 is %2, not %3.").arg(clipId, next, toClipId),
                     QJsonObject{{QStringLiteral("reason"), QStringLiteral("not_neighbours")}, {QStringLiteral("nextClipId"), next}});
    if (const QJsonObject l = lockedError(before, {clipId, next}); !l.isEmpty()) return l;
    if (const QJsonObject e = checkTransitionOptions(o, track, QString()); !e.isEmpty()) return e;
    m_panel->setProperty("lastNotice", QString());     // the same refusal twice is two refusals
    return transitionResult(run("applyTransitionById", {clipId, cleanOptions(o, track, QString()).toVariantMap()}, ctx, before), before, clipId);
}

QJsonObject EditCommands::setTransition(const QString &clipId, const QJsonObject &o, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    const QJsonObject a = before.clip(clipId);
    if (a.isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    if (!a.value(QStringLiteral("hasTransition")).toBool())
        return error(QStringLiteral("not_found"), QStringLiteral("Clip %1 has no transition at its end (list_transitions shows them).").arg(clipId));
    if (o.isEmpty())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("Nothing to change: give a duration, type, border or invert."));
    QStringList ids{clipId};
    if (o.contains(QStringLiteral("duration"))) ids << a.value(QStringLiteral("transitionOriginalBId")).toString();
    if (const QJsonObject l = lockedError(before, ids); !l.isEmpty()) return l;
    const QString track = a.value(QStringLiteral("trackId")).toString(), type = a.value(QStringLiteral("transitionType")).toString();
    if (const QJsonObject e = checkTransitionOptions(o, track, type); !e.isEmpty()) return e;
    m_panel->setProperty("lastNotice", QString());     // the same refusal twice is two refusals
    return transitionResult(run("changeTransition", {clipId, cleanOptions(o, track, type.isEmpty() ? QStringLiteral("dissolve") : type).toVariantMap()},
                                ctx, before), before, clipId);
}

QJsonObject EditCommands::removeTransition(const QString &clipId, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    const QJsonObject a = before.clip(clipId);
    if (a.isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    if (!a.value(QStringLiteral("hasTransition")).toBool())
        return error(QStringLiteral("not_found"), QStringLiteral("Clip %1 has no transition at its end (list_transitions shows them).").arg(clipId));
    if (const QJsonObject l = lockedError(before, {clipId, a.value(QStringLiteral("transitionOriginalBId")).toString()}); !l.isEmpty()) return l;
    m_panel->setProperty("lastNotice", QString());     // the same refusal twice is two refusals
    return transitionResult(run("removeTransitionById", {clipId}, ctx, before), before, clipId);
}

namespace {
QString compact(const QJsonObject &o) { return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)); }
QJsonObject answerOf(const QString &json)
{
    QJsonObject o = QJsonDocument::fromJson(json.toUtf8()).object();
    o.insert(QStringLiteral("ok"), !o.contains(QStringLiteral("error")));
    return o;
}
} // namespace

QJsonObject EditCommands::subtitles(const QJsonObject &o, const EditContext &ctx)
{
    if (const QJsonObject g = guard(); !g.isEmpty()) return g;
    QVariant ret;
    QJsonObject res = run("subtitleCommand", {compact(o)}, ctx, snapshot(), &ret);
    if (!res.value(QStringLiteral("ok")).toBool()) return res;
    const QJsonObject a = answerOf(plain(ret).toString());
    if (!a.value(QStringLiteral("ok")).toBool()) return a;
    for (auto it = a.begin(); it != a.end(); ++it) res.insert(it.key(), it.value());
    return res;
}

QJsonObject EditCommands::transcripts(const QJsonObject &o) const
{
    if (const QString why = busyReason(); why == QLatin1String("no_timeline") || why == QLatin1String("no_project"))
        return guard();
    QVariant ret;
    if (!invoke("transcriptCommand", &ret, {compact(o)}))
        return error(QStringLiteral("engine_error"), QStringLiteral("TimelinePanel.transcriptCommand could not be called"));
    return answerOf(plain(ret).toString());
}

QJsonObject EditCommands::subtitlesOf(const QJsonObject &o) const
{
    const QString why = busyReason();
    if (why == QLatin1String("no_timeline") || why == QLatin1String("no_project")) return guard();
    const QJsonArray all = QJsonDocument::fromJson(snapshot().raw.toUtf8()).object().value(QStringLiteral("subtitles")).toArray();
    const QString id = o.value(QStringLiteral("trackId")).toString();
    const double from = o.value(QStringLiteral("from_s")).toDouble(0), to = o.value(QStringLiteral("to_s")).toDouble(1e12);
    const auto ms = [](double s) { return std::round(s * 1000) / 1000; };
    QJsonArray tracks;
    for (const QJsonValue &v : all) {
        const QJsonObject t = v.toObject();
        const QJsonArray l = t.value(QStringLiteral("lines")).toArray();
        QJsonObject r{{QStringLiteral("trackId"), t.value(QStringLiteral("id"))}, {QStringLiteral("name"), t.value(QStringLiteral("name"))},
                      {QStringLiteral("visible"), !t.value(QStringLiteral("hidden")).toBool()}, {QStringLiteral("locked"), t.value(QStringLiteral("locked"))},
                      {QStringLiteral("look"), t.value(QStringLiteral("look"))}, {QStringLiteral("lineCount"), l.size()}};
        if (!id.isEmpty() && r.value(QStringLiteral("trackId")).toString() != id) continue;
        if (!id.isEmpty() || all.size() == 1) {
            QJsonArray lines;
            for (const QJsonValue &lv : l) {
                const QJsonObject x = lv.toObject();
                const double s = x.value(QStringLiteral("s")).toDouble(), e = x.value(QStringLiteral("e")).toDouble();
                if (e <= from || s >= to) continue;
                QJsonObject line{{QStringLiteral("id"), x.value(QStringLiteral("id"))}, {QStringLiteral("start_s"), ms(s)}, {QStringLiteral("end_s"), ms(e)},
                                 {QStringLiteral("text"), x.value(QStringLiteral("text"))}};
                if (x.value(QStringLiteral("edited")).toBool()) line.insert(QStringLiteral("corrected"), true);
                lines.append(line);
            }
            r.insert(QStringLiteral("lines"), lines);
        }
        tracks.append(r);
    }
    if (!id.isEmpty() && tracks.isEmpty())
        return error(QStringLiteral("not_found"), QStringLiteral("No subtitle track %1.").arg(id));
    return {{QStringLiteral("ok"), true}, {QStringLiteral("tracks"), tracks}};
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

// The panel's function says why it did nothing.
static QJsonObject orReason(const QJsonObject &res, const QVariant &why)
{
    const QString w = why.toString();
    return w.isEmpty() ? res : EditCommands::error(w.endsWith(QLatin1String("is locked.")) ? QStringLiteral("track_locked") : QStringLiteral("invalid_argument"), w);
}

QJsonObject EditCommands::moveClips(const QStringList &clipIds, std::optional<double> startSeconds, const QString &trackId, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (clipIds.isEmpty()) return error(QStringLiteral("invalid_argument"), QStringLiteral("clipIds is empty."));
    const Snapshot before = snapshot();
    for (const QString &id : clipIds)
        if (before.clip(id).isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(id));
    if (!trackId.isEmpty() && before.trackRow(trackId) < 0)
        return error(QStringLiteral("not_found"), QStringLiteral("No track %1").arg(trackId));
    if (const QJsonObject l = lockedError(before, clipIds); !l.isEmpty()) return l;
    const double start = startSeconds.value_or(before.clip(clipIds.first()).value(QStringLiteral("startTime")).toDouble());
    QVariant why;
    const QJsonObject res = run("moveClips", {toVariant(clipIds), start, trackId}, ctx, before, &why);
    return orReason(res, why);
}

QJsonObject EditCommands::trimClip(const QString &clipId, const QString &side, double atSeconds, std::optional<bool> ripple, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Snapshot before = snapshot();
    if (before.clip(clipId).isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    if (side != QLatin1String("start") && side != QLatin1String("end"))
        return error(QStringLiteral("invalid_argument"), QStringLiteral("side must be start or end."));
    if (const QJsonObject l = lockedError(before, {clipId}); !l.isEmpty()) return l;
    QVariant why;
    const QJsonObject res = run("trimClipTo", {clipId, side, atSeconds, ripple.value_or(m_panel->property("rippleEditEnabled").toBool())}, ctx, before, &why);
    return orReason(res, why);
}

QJsonObject EditCommands::setClipSpeed(const QStringList &clipIds, double speed, std::optional<bool> ripple, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (clipIds.isEmpty()) return error(QStringLiteral("invalid_argument"), QStringLiteral("clipIds is empty."));
    const Snapshot before = snapshot();
    for (const QString &id : clipIds)
        if (before.clip(id).isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(id));
    if (const QJsonObject l = lockedError(before, clipIds); !l.isEmpty()) return l;
    const bool move = ripple.value_or(m_panel->property("rippleEditEnabled").toBool());
    QVariant why;
    const QJsonObject res = run("setClipsSpeed", {toVariant(clipIds), speed, move}, ctx, before, &why);
    if (!why.toString().isEmpty()) return error(QStringLiteral("invalid_argument"), why.toString());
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

QJsonObject frameTimes(qint64 frame, double fps, const QString &base)
{
    return QJsonObject{{base + QStringLiteral("_s"), TimeFmt::round6(TimeFmt::secondsOfFrame(frame, fps))},
                       {base + QStringLiteral("_tc"), TimeFmt::timecodeOfFrame(frame, fps)},
                       {base + QStringLiteral("_frame"), double(frame)}};
}

// A new effect id in the form the QML side makes (fx_<ms>_<n>); the counter
// starts above the QML side's random 0..9999 so the two never collide.
QString freshEffectId()
{
    static quint64 n = 10000;
    return QStringLiteral("fx_%1_%2").arg(QDateTime::currentMSecsSinceEpoch()).arg(n++);
}

QJsonValue nullIfEmpty(const QString &s)
{
    return s.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(s);
}

// The error of a batch item: itemIndex in the details, "items[i]: " in front.
QJsonObject withItem(QJsonObject err, int index)
{
    QJsonObject e = err.value(QStringLiteral("error")).toObject();
    QJsonObject d = e.value(QStringLiteral("details")).toObject();
    d.insert(QStringLiteral("itemIndex"), index);
    e.insert(QStringLiteral("details"), d);
    e.insert(QStringLiteral("message"), QStringLiteral("clips[%1]: ").arg(index) + e.value(QStringLiteral("message")).toString());
    err.insert(QStringLiteral("error"), e);
    return err;
}

} // namespace

namespace {

// A corrector's "qualifier" / "windows" (Colour tab Qualifier / Window
// palettes; the engine's meaning: gstgradegraphcommon.h, GgMatte). Every
// number on the palettes' 0..100 scale unless noted. "" when fine, else the
// message (with the node id, the field and its range).
QString checkMatteParam(const QString &id, const QString &key, const QJsonValue &v)
{
    auto num = [&](const QJsonObject &o, const QString &where, const QString &k, double lo, double hi) -> QString {
        if (!o.contains(k)) return {};
        const QJsonValue x = o.value(k);
        if (!x.isDouble() || x.toDouble() < lo || x.toDouble() > hi)
            return QStringLiteral("node %1: %2.%3 must be a number %4..%5 (got %6).")
                .arg(id, where, k).arg(lo).arg(hi).arg(x.toVariant().toString());
        return {};
    };
    auto boolean = [&](const QJsonObject &o, const QString &where, const QString &k) -> QString {
        if (o.contains(k) && !o.value(k).isBool())
            return QStringLiteral("node %1: %2.%3 must be true or false.").arg(id, where, k);
        return {};
    };
    auto known = [&](const QJsonObject &o, const QString &where, const QStringList &keys) -> QString {
        for (auto it = o.begin(); it != o.end(); ++it)
            if (!keys.contains(it.key()))
                return QStringLiteral("node %1: unknown field %2.%3 (known: %4).")
                    .arg(id, where, it.key(), keys.join(QStringLiteral(", ")));
        return {};
    };
    QString e;
    if (key == QLatin1String("key")) {              // gstgradekeycommon.h gg_key_parse
        if (!v.isObject()) return QStringLiteral("node %1: key must be an object.").arg(id);
        const QJsonObject k = v.toObject();
        const QString where = QStringLiteral("key");
        const struct { const char *k; double lo, hi; } ranges[] = {
            {"inGain", 0, 4}, {"inOffset", -1, 1}, {"inBlurR", 0, 100}, {"inBlurHV", -100, 100},
            {"outGain", 0, 4}, {"outOffset", -1, 1}, {"qualGain", 0, 4}, {"qualOffset", -1, 1}};
        QStringList names{QStringLiteral("inInvert"), QStringLiteral("inMask"), QStringLiteral("qualMask")};
        for (const QString &b : std::as_const(names))
            if (!(e = boolean(k, where, b)).isEmpty()) return e;
        for (const auto &r : ranges) {
            names << QLatin1String(r.k);
            if (!(e = num(k, where, QLatin1String(r.k), r.lo, r.hi)).isEmpty()) return e;
        }
        return known(k, where, names);
    }
    if (key == QLatin1String("qualifier")) {
        if (!v.isObject()) return QStringLiteral("node %1: qualifier must be an object.").arg(id);
        const QJsonObject q = v.toObject();
        static const QStringList kTop{QStringLiteral("mode"), QStringLiteral("invert"), QStringLiteral("hue"),
                                      QStringLiteral("sat"), QStringLiteral("lum"), QStringLiteral("red"),
                                      QStringLiteral("green"), QStringLiteral("blue"), QStringLiteral("finesse"), QStringLiteral("d3")};
        if (!(e = known(q, QStringLiteral("qualifier"), kTop)).isEmpty()) return e;
        static const QStringList kModes{QStringLiteral("hsl"), QStringLiteral("rgb"), QStringLiteral("lum"), QStringLiteral("3d")};
        if (q.contains(QStringLiteral("mode")) && !kModes.contains(q.value(QStringLiteral("mode")).toString()))
            return QStringLiteral("node %1: qualifier.mode must be one of %2.").arg(id, kModes.join(QStringLiteral(", ")));
        if (!(e = boolean(q, QStringLiteral("qualifier"), QStringLiteral("invert"))).isEmpty()) return e;
        for (const char *row : {"hue", "sat", "lum", "red", "green", "blue"}) {
            const QString r = QLatin1String(row);
            if (!q.contains(r)) continue;
            if (!q.value(r).isObject()) return QStringLiteral("node %1: qualifier.%2 must be an object.").arg(id, r);
            const QJsonObject o = q.value(r).toObject();
            const QString where = QStringLiteral("qualifier.") + r;
            const QStringList keys = r == QLatin1String("hue")
                ? QStringList{QStringLiteral("on"), QStringLiteral("center"), QStringLiteral("width"), QStringLiteral("soft"), QStringLiteral("sym")}
                : QStringList{QStringLiteral("on"), QStringLiteral("low"), QStringLiteral("high"), QStringLiteral("lsoft"), QStringLiteral("hsoft")};
            if (!(e = known(o, where, keys)).isEmpty()) return e;
            if (!(e = boolean(o, where, QStringLiteral("on"))).isEmpty()) return e;
            for (int i = 1; i < keys.size(); ++i)
                if (!(e = num(o, where, keys[i], keys[i] == QLatin1String("sym") ? -100 : 0, 100)).isEmpty()) return e;
        }
        if (q.contains(QStringLiteral("d3"))) {             // gstgradeq3.h
            if (!q.value(QStringLiteral("d3")).isObject()) return QStringLiteral("node %1: qualifier.d3 must be an object.").arg(id);
            const QJsonObject d = q.value(QStringLiteral("d3")).toObject();
            const QString where = QStringLiteral("qualifier.d3");
            const struct { const char *k; double lo, hi; } ranges[] = {
                {"tol", 0, 100}, {"soft", 0, 100}, {"x", -100, 100}, {"y", -100, 100}, {"angle", -180, 180},
                {"low", 0, 100}, {"high", 0, 100}, {"lsoft", 0, 100}, {"hsoft", 0, 100}};
            QStringList names{QStringLiteral("kind"), QStringLiteral("adaptive"), QStringLiteral("strokes")};
            for (const auto &r : ranges) {
                names << QLatin1String(r.k);
                if (!(e = num(d, where, QLatin1String(r.k), r.lo, r.hi)).isEmpty()) return e;
            }
            if (!(e = known(d, where, names)).isEmpty()) return e;
            if (!(e = boolean(d, where, QStringLiteral("adaptive"))).isEmpty()) return e;
            static const QStringList kKinds{QStringLiteral("flat"), QStringLiteral("soft"), QStringLiteral("tight"), QStringLiteral("luma")};
            if (d.contains(QStringLiteral("kind")) && !kKinds.contains(d.value(QStringLiteral("kind")).toString()))
                return QStringLiteral("node %1: qualifier.d3.kind must be one of %2.").arg(id, kKinds.join(QStringLiteral(", ")));
            if (d.contains(QStringLiteral("strokes")) && !d.value(QStringLiteral("strokes")).isArray())
                return QStringLiteral("node %1: qualifier.d3.strokes must be an array.").arg(id);
            const auto unit = [](const QJsonValue &x, int n) {
                const QJsonArray a = x.toArray();
                bool ok = a.size() == n;
                for (const QJsonValue &c : a) ok = ok && c.isDouble() && c.toDouble() >= 0 && c.toDouble() <= 1;
                return ok;
            };
            int colours = 0;
            const QJsonArray strokes = d.value(QStringLiteral("strokes")).toArray();
            for (int i = 0; i < strokes.size(); ++i) {
                const QString at = QStringLiteral("qualifier.d3.strokes[%1]").arg(i);
                if (!strokes[i].isObject()) return QStringLiteral("node %1: %2 must be an object.").arg(id, at);
                const QJsonObject s = strokes[i].toObject();
                if (!(e = known(s, at, {QStringLiteral("on"), QStringLiteral("sub"), QStringLiteral("colors"), QStringLiteral("points")})).isEmpty()) return e;
                for (const char *b : {"on", "sub"})
                    if (!(e = boolean(s, at, QLatin1String(b))).isEmpty()) return e;
                const QJsonArray cs = s.value(QStringLiteral("colors")).toArray();
                if (cs.isEmpty()) return QStringLiteral("node %1: %2.colors needs at least one colour [r, g, b], each 0..1.").arg(id, at);
                for (const QJsonValue &c : cs)
                    if (!unit(c, 3)) return QStringLiteral("node %1: %2.colors: every colour is [r, g, b], each 0..1.").arg(id, at);
                for (const QJsonValue &p : s.value(QStringLiteral("points")).toArray())
                    if (!unit(p, 2)) return QStringLiteral("node %1: %2.points: every point is [x, y], each 0..1.").arg(id, at);
                colours += int(cs.size());
            }
            constexpr int kMaxColours = 128;            // GCC_Q3_MAX
            if (colours > kMaxColours) return QStringLiteral("node %1: qualifier.d3 has more than %2 colours.").arg(id).arg(kMaxColours);
        }
        if (q.contains(QStringLiteral("finesse"))) {
            if (!q.value(QStringLiteral("finesse")).isObject())
                return QStringLiteral("node %1: qualifier.finesse must be an object.").arg(id);
            const QJsonObject f = q.value(QStringLiteral("finesse")).toObject();
            const QString where = QStringLiteral("qualifier.finesse");
            static const QStringList kFin{QStringLiteral("preFilter"), QStringLiteral("cleanBlack"), QStringLiteral("cleanWhite"),
                                          QStringLiteral("blackClip"), QStringLiteral("whiteClip"), QStringLiteral("blurRadius"),
                                          QStringLiteral("inOutRatio"), QStringLiteral("denoise"), QStringLiteral("morph"),
                                          QStringLiteral("radius"), QStringLiteral("iterations"), QStringLiteral("shadow"),
                                          QStringLiteral("midtone"), QStringLiteral("highlight"), QStringLiteral("postFilter")};
            if (!(e = known(f, where, kFin)).isEmpty()) return e;
            for (const QString &k : kFin) {
                if (k == QLatin1String("morph")) {
                    static const QStringList kMorph{QStringLiteral("shrink"), QStringLiteral("grow"), QStringLiteral("open"), QStringLiteral("close")};
                    if (f.contains(k) && !kMorph.contains(f.value(k).toString()))
                        return QStringLiteral("node %1: %2.morph must be one of %3.").arg(id, where, kMorph.join(QStringLiteral(", ")));
                    continue;
                }
                const double lo = k == QLatin1String("inOutRatio") ? -100 : k == QLatin1String("iterations") ? 1 : 0;
                const double hi = k == QLatin1String("iterations") ? 10 : 100;
                if (!(e = num(f, where, k, lo, hi)).isEmpty()) return e;
            }
        }
        return {};
    }
    // windows
    if (!v.isArray()) return QStringLiteral("node %1: windows must be an array.").arg(id);
    const QJsonArray ws = v.toArray();
    constexpr int kMaxWindows = 16;                 // GG_MAX_WINDOWS
    constexpr int kMaxPoints = 256;                 // GG_MAX_WINDOW_POINTS (a curve: / 10)
    int on = 0;
    for (int i = 0; i < ws.size(); ++i) {
        if (!ws[i].isObject()) return QStringLiteral("node %1: windows[%2] must be an object.").arg(id).arg(i);
        const QJsonObject w = ws[i].toObject();
        const QString where = QStringLiteral("windows[%1]").arg(i);
        static const QStringList kWin{QStringLiteral("type"), QStringLiteral("name"), QStringLiteral("on"), QStringLiteral("invert"),
                                      QStringLiteral("size"), QStringLiteral("aspect"), QStringLiteral("pan"), QStringLiteral("tilt"),
                                      QStringLiteral("rotate"), QStringLiteral("opacity"), QStringLiteral("soft1"), QStringLiteral("soft2"),
                                      QStringLiteral("soft3"), QStringLiteral("soft4"), QStringLiteral("inside"), QStringLiteral("outside"),
                                      QStringLiteral("softSides"), QStringLiteral("points"), QStringLiteral("track")};
        if (!(e = known(w, where, kWin)).isEmpty()) return e;
        static const QStringList kTypes{QStringLiteral("linear"), QStringLiteral("circle"), QStringLiteral("polygon"),
                                        QStringLiteral("curve"), QStringLiteral("gradient")};
        const QString type = w.value(QStringLiteral("type")).toString();
        if (!kTypes.contains(type))
            return QStringLiteral("node %1: %2.type must be one of %3.").arg(id, where, kTypes.join(QStringLiteral(", ")));
        if (w.contains(QStringLiteral("name")) && !w.value(QStringLiteral("name")).isString())
            return QStringLiteral("node %1: %2.name must be a string.").arg(id, where);
        if (!(e = boolean(w, where, QStringLiteral("on"))).isEmpty()) return e;
        if (!(e = boolean(w, where, QStringLiteral("invert"))).isEmpty()) return e;
        if (!(e = boolean(w, where, QStringLiteral("softSides"))).isEmpty()) return e;
        const struct { const char *k; double lo, hi; } ranges[] = {
            {"size", 0, 400}, {"aspect", 0, 100}, {"pan", -200, 300}, {"tilt", -200, 300}, {"rotate", -360, 360},
            {"opacity", 0, 100}, {"soft1", 0, 100}, {"soft2", 0, 100}, {"soft3", 0, 100}, {"soft4", 0, 100},
            {"inside", 0, 100}, {"outside", 0, 100}};
        for (const auto &r : ranges)
            if (!(e = num(w, where, QLatin1String(r.k), r.lo, r.hi)).isEmpty()) return e;
        if (w.contains(QStringLiteral("track"))) {
            if (!w.value(QStringLiteral("track")).isObject()) return QStringLiteral("node %1: %2.track must be an object {x, y, s, r}.").arg(id, where);
            const QJsonObject t = w.value(QStringLiteral("track")).toObject();
            const QString at = where + QStringLiteral(".track");
            if (!(e = known(t, at, {QStringLiteral("x"), QStringLiteral("y"), QStringLiteral("s"), QStringLiteral("r")})).isEmpty()) return e;
            const struct { const char *k; double lo, hi; } tr[] = {{"x", -10000, 10000}, {"y", -10000, 10000}, {"s", 0, 1000}, {"r", -360000, 360000}};
            for (const auto &r : tr)
                if (!(e = num(t, at, QLatin1String(r.k), r.lo, r.hi)).isEmpty()) return e;
        }
        if (w.contains(QStringLiteral("points"))) {
            const QJsonValue pv = w.value(QStringLiteral("points"));
            if (!pv.isArray()) return QStringLiteral("node %1: %2.points must be an array of [x, y].").arg(id, where);
            const QJsonArray pts = pv.toArray();
            const int max = type == QLatin1String("curve") ? kMaxPoints / 10 : kMaxPoints;
            if (pts.size() > max)
                return QStringLiteral("node %1: %2 has %3 points, a %4 window takes at most %5.")
                    .arg(id, where).arg(pts.size()).arg(type).arg(max);
            for (const QJsonValue &p : pts) {
                const QJsonArray a = p.toArray();
                if (!p.isArray() || a.size() != 2 || !a[0].isDouble() || !a[1].isDouble()
                    || std::fabs(a[0].toDouble()) > 10 || std::fabs(a[1].toDouble()) > 10)
                    return QStringLiteral("node %1: %2.points must be [x, y] pairs of numbers -10..10 (relative to the window box).").arg(id, where);
            }
        }
        if (w.value(QStringLiteral("on")).toBool(false) && ++on > kMaxWindows)
            return QStringLiteral("node %1: at most %2 windows may be on.").arg(id).arg(kMaxWindows);
    }
    return {};
}

// The key side of a grade: keyMixers [{id, x, y, params: {inputs: [{mode:
// add|subtract|intersect, invert}]}}] and keyLinks [{from, to, port}] between
// correctors (one key input), key mixers and "out" (the alpha output). Adds them to nodeType / inputsOf
// (one cycle check for picture and key links). "" when fine.
QString checkGradeKeys(const QJsonObject &g, QHash<QString, QString> &nodeType, QHash<QString, QStringList> &inputsOf)
{
    constexpr int kMaxPorts = 256;                  // GG_MAX_PORTS
    const QString mixerType = QStringLiteral("keymixer");
    for (const char *k : {"keyMixers", "keyLinks"}) {
        const QJsonValue v = g.value(QLatin1String(k));
        if (!v.isUndefined() && !v.isNull() && !v.isArray()) return QStringLiteral("%1 must be an array.").arg(QLatin1String(k));
    }
    auto unknown = [](const QJsonObject &o, const QStringList &keys) -> QString {
        for (auto it = o.begin(); it != o.end(); ++it) if (!keys.contains(it.key())) return it.key();
        return {};
    };
    for (const QJsonValue &v : g.value(QStringLiteral("keyMixers")).toArray()) {
        const QJsonObject m = v.toObject();
        const QString id = m.value(QStringLiteral("id")).toString();
        if (id.isEmpty() || id == QLatin1String("src") || id == QLatin1String("out") || id.contains(QLatin1Char('/')))
            return QStringLiteral("every key mixer needs an id (not src, out or with '/').");
        if (nodeType.contains(id)) return QStringLiteral("duplicate node id %1.").arg(id);
        QString u = unknown(m, {QStringLiteral("id"), QStringLiteral("x"), QStringLiteral("y"), QStringLiteral("params")});
        if (!u.isEmpty()) return QStringLiteral("key mixer %1: unknown field %2.").arg(id, u);
        for (const char *k : {"x", "y"})
            if (m.contains(QLatin1String(k)) && !m.value(QLatin1String(k)).isDouble())
                return QStringLiteral("key mixer %1: %2 must be a number.").arg(id, QLatin1String(k));
        const QJsonValue pv = m.value(QStringLiteral("params"));
        const QJsonObject p = pv.toObject();
        const QJsonValue iv = p.value(QStringLiteral("inputs"));
        u = unknown(p, {QStringLiteral("inputs")});
        if ((!pv.isUndefined() && !pv.isObject()) || (!iv.isUndefined() && !iv.isArray()) || !u.isEmpty())
            return QStringLiteral("key mixer %1: params takes only inputs, an array.").arg(id);
        if (iv.toArray().size() > kMaxPorts) return QStringLiteral("key mixer %1: at most %2 inputs.").arg(id).arg(kMaxPorts);
        for (const QJsonValue &x : iv.toArray()) {
            const QJsonObject in = x.toObject();
            static const QStringList kModes{QStringLiteral("add"), QStringLiteral("subtract"), QStringLiteral("intersect")};
            if (!x.isObject() || !unknown(in, {QStringLiteral("mode"), QStringLiteral("invert")}).isEmpty()
                || (in.contains(QStringLiteral("mode")) && !kModes.contains(in.value(QStringLiteral("mode")).toString()))
                || (in.contains(QStringLiteral("invert")) && !in.value(QStringLiteral("invert")).isBool()))
                return QStringLiteral("key mixer %1: an input is {mode: add | subtract | intersect, invert: true | false}.").arg(id);
        }
        nodeType.insert(id, mixerType);
    }
    QSet<QString> taken;
    int li = 0;
    for (const QJsonValue &v : g.value(QStringLiteral("keyLinks")).toArray()) {
        ++li;
        const QJsonObject l = v.toObject();
        if (!v.isObject() || !unknown(l, {QStringLiteral("from"), QStringLiteral("to"), QStringLiteral("port")}).isEmpty())
            return QStringLiteral("key link %1 must be {from, to, port}.").arg(li);
        const QString from = l.value(QStringLiteral("from")).toString(), to = l.value(QStringLiteral("to")).toString();
        for (const QString &end : {from, to}) {
            if (end == QLatin1String("out") && end == to && from != to) continue;       // the alpha output
            const QString t = nodeType.value(end);
            if (t != QLatin1String("corrector") && t != mixerType)
                return QStringLiteral("key link %1: \"%2\" is not a corrector or a key mixer of this grade.").arg(li).arg(end);
        }
        const double port = l.contains(QStringLiteral("port")) ? l.value(QStringLiteral("port")).toDouble(-1) : 0;
        if (port < 0 || port != std::floor(port) || port >= kMaxPorts)
            return QStringLiteral("key link %1: port must be an integer 0..%2.").arg(li).arg(kMaxPorts - 1);
        if (port != 0 && nodeType.value(to) != mixerType)
            return QStringLiteral("key link %1: %2 has one key input (port 0).").arg(li).arg(to);
        const QString key = to + QLatin1Char('#') + QString::number(int(port));
        if (taken.contains(key))
            return QStringLiteral("key link %1: key input %2 of %3 already has a link.").arg(li).arg(int(port)).arg(to);
        taken.insert(key);
        inputsOf[to].append(from);
    }
    return {};
}

// A grade entry (ClipEffects.h): nodes of type corrector|lut3d|parallel|layer|splitter|combiner|media
// (a corrector may carry params.lut / lutIntensity; nodes may carry locked / color)
// with unique non-empty ids (not "src"/"out"), params of the right types, and
// optional links forming a valid graph (endpoints exist or src/out, one link
// per input port, port 0 for one-input nodes and out, no cycle), and the key
// side: optional keyMixers / keyLinks (checkGradeKeys). The engine
// re-checks the same rules (src/core/gl/gstgradegraphcommon.h) and passes an
// invalid graph through. {} when fine.
QJsonObject checkGradeEntry(const QJsonObject &g)
{
    auto bad = [](const QString &m) { return EditCommands::error(QStringLiteral("invalid_argument"), QStringLiteral("grade: ") + m); };
    static const QStringList kModes{
        QStringLiteral("normal"), QStringLiteral("add"), QStringLiteral("subtract"), QStringLiteral("multiply"),
        QStringLiteral("screen"), QStringLiteral("overlay"), QStringLiteral("softlight"), QStringLiteral("hardlight"),
        QStringLiteral("difference"), QStringLiteral("lighten"), QStringLiteral("darken"), QStringLiteral("color"),
        QStringLiteral("luminosity")};
    constexpr int kMaxPorts = 256;
    if (g.contains(QStringLiteral("enabled")) && !g.value(QStringLiteral("enabled")).isBool())
        return bad(QStringLiteral("enabled must be true or false."));
    const QJsonValue nv = g.value(QStringLiteral("nodes"));
    if (!nv.isUndefined() && !nv.isArray()) return bad(QStringLiteral("nodes must be an array."));
    QHash<QString, QString> nodeType;       // id -> type
    QString between;
    for (const QJsonValue &v : nv.toArray()) {
        if (!v.isObject()) return bad(QStringLiteral("every node must be an object."));
        const QJsonObject n = v.toObject();
        const QString id = n.value(QStringLiteral("id")).toString();
        if (id.isEmpty()) return bad(QStringLiteral("every node needs an id."));
        if (id == QLatin1String("src") || id == QLatin1String("out") || id.contains(QLatin1Char('/')))
            return bad(QStringLiteral("node id %1 is reserved or contains '/'.").arg(id));
        if (nodeType.contains(id)) return bad(QStringLiteral("duplicate node id %1.").arg(id));
        const QString type = n.value(QStringLiteral("type")).toString();
        const bool mixer = type == QLatin1String("parallel") || type == QLatin1String("layer");
        const bool channels = type == QLatin1String("splitter") || type == QLatin1String("combiner");
        if (type != QLatin1String("corrector") && type != QLatin1String("lut3d") && !mixer && !channels && type != QLatin1String("media") && type != QLatin1String("between"))
            return bad(QStringLiteral("node %1: type must be corrector, lut3d, parallel, layer, splitter, combiner, media or between.").arg(id));
        if (type == QLatin1String("between")) {                        // TrackBetween.h
            if (!between.isEmpty()) return bad(QStringLiteral("node %1: at most one between node.").arg(id));
            between = id;
        }
        nodeType.insert(id, type);
        if (n.contains(QStringLiteral("enabled")) && !n.value(QStringLiteral("enabled")).isBool())
            return bad(QStringLiteral("node %1: enabled must be true or false.").arg(id));
        for (const char *k : {"x", "y"})
            if (n.contains(QLatin1String(k)) && !n.value(QLatin1String(k)).isDouble())
                return bad(QStringLiteral("node %1: %2 must be a number.").arg(id, QLatin1String(k)));
        if (n.contains(QStringLiteral("label")) && !n.value(QStringLiteral("label")).isString())
            return bad(QStringLiteral("node %1: label must be a string.").arg(id));
        if (n.contains(QStringLiteral("locked")) && !n.value(QStringLiteral("locked")).isBool())
            return bad(QStringLiteral("node %1: locked must be true or false.").arg(id));
        if (n.contains(QStringLiteral("color")) && !n.value(QStringLiteral("color")).isString())
            return bad(QStringLiteral("node %1: color must be a string (a colour name or #rrggbb).").arg(id));
        const QJsonValue pv = n.value(QStringLiteral("params"));
        if (!pv.isUndefined() && !pv.isObject()) return bad(QStringLiteral("node %1: params must be an object.").arg(id));
        const QJsonObject params = pv.toObject();
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (channels)
                return bad(QStringLiteral("node %1: a %2 has no parameters (%3).").arg(id, type, it.key()));
            if (type == QLatin1String("media")) {                       // gstgradegraphcommon.h
                static const QHash<QString, QPair<double, double>> kMedia{{QStringLiteral("x"), {-200, 200}}, {QStringLiteral("y"), {-200, 200}},
                                                                          {QStringLiteral("scale"), {1, 1000}}, {QStringLiteral("opacity"), {0, 100}}};
                if (it.key() == QLatin1String("location")) {
                    if (!it.value().isString()) return bad(QStringLiteral("node %1: location must be a string (the path of a picture).").arg(id));
                } else if (it.key() == QLatin1String("fit")) {
                    if (!QStringList{QStringLiteral("fit"), QStringLiteral("fill"), QStringLiteral("stretch")}.contains(it.value().toString()))
                        return bad(QStringLiteral("node %1: fit must be fit, fill or stretch.").arg(id));
                } else if (const auto r = kMedia.constFind(it.key()); r == kMedia.constEnd()) {
                    return bad(QStringLiteral("node %1: a media node has location, fit, x, y, scale and opacity (%2).").arg(id, it.key()));
                } else if (const double v = it.value().toDouble(r->first - 1); !it.value().isDouble() || v < r->first || v > r->second) {
                    return bad(QStringLiteral("node %1: %2 must be a number %3..%4.").arg(id, it.key()).arg(r->first).arg(r->second));
                }
                continue;
            }
            if (type == QLatin1String("parallel"))
                return bad(QStringLiteral("node %1: a parallel mixer has no parameters (%2).").arg(id, it.key()));
            if (type == QLatin1String("layer")) {
                if (it.key() == QLatin1String("mode")) {
                    if (!kModes.contains(it.value().toString()))
                        return bad(QStringLiteral("node %1: mode must be one of %2.").arg(id, kModes.join(QStringLiteral(", "))));
                } else if (it.key() == QLatin1String("opacity")) {
                    const double o = it.value().toDouble(-1);
                    if (!it.value().isDouble() || o < 0.0 || o > 1.0)
                        return bad(QStringLiteral("node %1: opacity must be a number 0..1.").arg(id));
                } else {
                    return bad(QStringLiteral("node %1: a layer mixer has only mode and opacity (%2).").arg(id, it.key()));
                }
                continue;
            }
            if (type == QLatin1String("between") && it.key() == QLatin1String("over")) {
                const QString over = it.value().toString();
                if (!over.startsWith(QLatin1Char('V')) || over.mid(1).toInt() < 2)
                    return bad(QStringLiteral("node %1: over must be a video track above the clip, e.g. \"V2\".").arg(id));
                continue;
            }
            const bool selects = type == QLatin1String("corrector") || type == QLatin1String("between");
            if (selects
                && (it.key() == QLatin1String("qualifier") || it.key() == QLatin1String("windows")
                    || (it.key() == QLatin1String("key") && type == QLatin1String("corrector")))) {
                const QString m = checkMatteParam(id, it.key(), it.value());
                if (!m.isEmpty()) return bad(m);
                continue;
            }
            if (type == QLatin1String("corrector") && it.key() == QLatin1String("fx")) {       // gstgradefxcommon.h
                if (!it.value().isArray()) return bad(QStringLiteral("node %1: fx must be an array of effects.").arg(id));
                int at = 0;
                for (const QJsonValue &fv : it.value().toArray()) {
                    const QString where = QStringLiteral("node %1: fx[%2]").arg(id).arg(at++);
                    const QJsonObject f = fv.toObject();
                    const QString ft = f.value(QLatin1String("type")).toString();
                    if (!ClipEffects::isNodeEffect(ft))
                        return bad(QStringLiteral("%1.type must be blur, mosaic, sharpen, glow, vignette, grain, crop, flip or rotate.").arg(where));
                    if (f.contains(QLatin1String("enabled")) && !f.value(QLatin1String("enabled")).isBool())
                        return bad(QStringLiteral("%1.enabled must be true or false.").arg(where));
                    const QJsonObject fp = f.value(QLatin1String("params")).toObject();
                    for (auto p = fp.begin(); p != fp.end(); ++p) {
                        const EffectParamInfo::Info *info = EffectParamInfo::find(ft, p.key());
                        if (!info)
                            return bad(QStringLiteral("%1: %2 has no parameter %3 (it has: %4).")
                                           .arg(where, ft, p.key(), EffectParamInfo::paramInfoJson(ft).keys().join(QStringLiteral(", "))));
                        if (!info->animatable) {        // a yes / no
                            if (!p.value().isBool()) return bad(QStringLiteral("%1.params.%2 must be true or false.").arg(where, p.key()));
                            continue;
                        }
                        const double v = p.value().toDouble(info->from - 1);
                        if (!p.value().isDouble() || v < info->from || v > info->to)
                            return bad(QStringLiteral("%1.params.%2 must be a number %3..%4.").arg(where, p.key()).arg(info->from).arg(info->to));
                    }
                }
                continue;
            }
            // The object mask: which object of the clip's recording, and its edge (set_object_mask).
            if (selects && it.key() == QLatin1String("objectMask")) {
                const QJsonObject o = it.value().toObject();
                const double grow = o.value(QLatin1String("grow")).toDouble(), soft = o.value(QLatin1String("soft")).toDouble();
                if (o.value(QLatin1String("object")).toString().isEmpty() || o.contains(QLatin1String("layers")) || std::abs(grow) > 50 || soft < 0 || soft > 100)
                    return bad(QStringLiteral("node %1: objectMask can only be passed on as get_clip gave it; change it with set_object_mask.").arg(id));
                continue;
            }
            if (type == QLatin1String("between"))
                return bad(QStringLiteral("node %1: a between node has over, qualifier, windows and objectMask (%2).").arg(id, it.key()));
            if (type == QLatin1String("corrector") && it.key() == QLatin1String("composite-mode")) {
                if (!kModes.contains(it.value().toString()))
                    return bad(QStringLiteral("node %1: composite-mode must be one of %2.").arg(id, kModes.join(QStringLiteral(", "))));
                continue;
            }
            if (type == QLatin1String("corrector") && it.key() == QLatin1String("lutIntensity")) {
                const double o = it.value().toDouble(-1);
                if (!it.value().isDouble() || o < 0.0 || o > 1.0)
                    return bad(QStringLiteral("node %1: lutIntensity must be a number 0..1.").arg(id));
                continue;
            }
            // Corrector numbers (gstgradecommon.h's tables): the engine silently
            // ignores an unknown name or a value outside its range and keeps the
            // neutral default, so refuse both here with the name and the range.
            if (type == QLatin1String("corrector") && it.key() != QLatin1String("curve-points")
                && it.key() != QLatin1String("lut")) {
                struct Range { double lo, hi; };
                static const QHash<QString, Range> kRanges = [] {
                    QHash<QString, Range> h;
                    const struct { const char *prefix; double lo, hi; } groups[] = {
                        {"lift-", -2.0, 2.0}, {"gamma-", -8.0, 8.0}, {"gain-", 0.0, 16.0}, {"offset-", -2.0, 2.0},
                        {"log-shadow-", -2.0, 2.0}, {"log-midtone-", -2.0, 2.0}, {"log-highlight-", -2.0, 2.0}};
                    for (const auto &gr : groups)
                        for (const char *c : {"master", "r", "g", "b"})
                            h.insert(QLatin1String(gr.prefix) + QLatin1String(c), {gr.lo, gr.hi});
                    for (const char *c : {"master", "r", "g", "b"})
                        h.insert(QLatin1String("curve-intensity-") + QLatin1String(c), {0.0, 100.0});
                    for (const char *p : {"clip-low-", "clip-high-", "clip-low-soft-", "clip-high-soft-"})
                        for (const char *c : {"r", "g", "b"})
                            h.insert(QLatin1String(p) + QLatin1String(c), {0.0, 100.0});
                    for (const char *p : {"mix-r-", "mix-g-", "mix-b-", "mono-"})
                        for (const char *c : {"r", "g", "b"})
                            h.insert(QLatin1String(p) + QLatin1String(c), {-2.0, 2.0});
                    const struct { const char *name; double lo, hi; } singles[] = {
                        {"mix-mono", 0.0, 1.0}, {"mix-lum", 0.0, 1.0},
                        {"contrast", 0.0, 8.0}, {"pivot", 0.0, 1.0}, {"saturation", 0.0, 8.0},
                        {"temperature", -5.0, 5.0}, {"tint", -5.0, 5.0}, {"hue", -180.0, 180.0},
                        {"lum-mix", 0.0, 100.0}, {"color-boost", -100.0, 100.0},
                        {"mid-detail", -100.0, 100.0}, {"log-low-range", 0.0, 1.0}, {"log-high-range", 0.0, 1.0},
                        {"lift-y", -2.0, 2.0}, {"gamma-y", -8.0, 8.0}, {"gain-y", 0.0, 16.0},
                        {"shadows", -100.0, 100.0}, {"highlights", -100.0, 100.0}};
                    for (const auto &sg : singles) h.insert(QLatin1String(sg.name), {sg.lo, sg.hi});
                    return h;
                }();
                const auto r = kRanges.constFind(it.key());
                if (r == kRanges.constEnd()) {
                    QStringList names = kRanges.keys();
                    names << QStringLiteral("curve-points") << QStringLiteral("lut") << QStringLiteral("lutIntensity")
                          << QStringLiteral("composite-mode")
                          << QStringLiteral("qualifier") << QStringLiteral("windows") << QStringLiteral("key") << QStringLiteral("objectMask") << QStringLiteral("fx");
                    names.sort();
                    return bad(QStringLiteral("node %1: unknown corrector parameter %2 (known: %3).")
                                   .arg(id, it.key(), names.join(QStringLiteral(", "))));
                }
                const double v = it.value().toDouble(r->lo - 1.0);
                if (!it.value().isDouble() || v < r->lo || v > r->hi)
                    return bad(QStringLiteral("node %1: %2 must be a number %3..%4 (got %5).")
                                   .arg(id, it.key()).arg(r->lo).arg(r->hi)
                                   .arg(it.value().toVariant().toString()));
                continue;
            }
            const bool stringParam = (type == QLatin1String("corrector")
                                      && (it.key() == QLatin1String("curve-points") || it.key() == QLatin1String("lut")))
                                  || (type == QLatin1String("lut3d") && it.key() == QLatin1String("lut-file"));
            if (stringParam ? !it.value().isString() : !it.value().isDouble())
                return bad(QStringLiteral("node %1: parameter %2 must be a %3.")
                               .arg(id, it.key(), stringParam ? QStringLiteral("string") : QStringLiteral("number")));
        }
    }

    QSet<QString> takenPorts;                    // "<to>#<port>"
    QHash<QString, QStringList> inputsOf;        // node -> from nodes
    const QJsonValue lv = g.value(QStringLiteral("links"));
    if (lv.isUndefined() || lv.isNull()) {       // the serial chain
        if (!between.isEmpty() && nv.toArray().last().toObject().value(QStringLiteral("id")).toString() != between)
            return bad(QStringLiteral("the between node %1 has to be the last one.").arg(between));
        QString prev;
        for (const QJsonValue &v : nv.toArray()) {
            const QString id = v.toObject().value(QStringLiteral("id")).toString();
            if (!prev.isEmpty()) inputsOf[id].append(prev);
            prev = id;
        }
    } else if (!lv.isArray()) {
        return bad(QStringLiteral("links must be an array."));
    }
    int li = 0;
    for (const QJsonValue &v : lv.toArray()) {
        ++li;
        if (!v.isObject()) return bad(QStringLiteral("link %1 must be an object.").arg(li));
        const QJsonObject l = v.toObject();
        for (auto it = l.begin(); it != l.end(); ++it)
            if (it.key() != QLatin1String("from") && it.key() != QLatin1String("to") && it.key() != QLatin1String("port")
                && it.key() != QLatin1String("fromPort"))
                return bad(QStringLiteral("link %1: unknown field %2.").arg(li).arg(it.key()));
        const QString from = l.value(QStringLiteral("from")).toString();
        const QString to = l.value(QStringLiteral("to")).toString();
        if (from.isEmpty() || to.isEmpty()) return bad(QStringLiteral("link %1 needs from and to.").arg(li));
        int port = 0;
        if (l.contains(QStringLiteral("port"))) {
            const QJsonValue pv = l.value(QStringLiteral("port"));
            const double d = pv.toDouble(-1);
            if (!pv.isDouble() || d < 0 || d != std::floor(d) || d >= kMaxPorts)
                return bad(QStringLiteral("link %1: port must be an integer 0..%2.").arg(li).arg(kMaxPorts - 1));
            port = int(d);
        }
        if (from == QLatin1String("src") && to == QLatin1String("out"))
            return bad(QStringLiteral("link %1: src cannot be linked straight to out (as in Resolve).").arg(li));
        if (from == QLatin1String("out")) return bad(QStringLiteral("link %1: nothing can come from out.").arg(li));
        if (to == QLatin1String("src")) return bad(QStringLiteral("link %1: nothing can go into src.").arg(li));
        if (from != QLatin1String("src") && !nodeType.contains(from))
            return bad(QStringLiteral("link %1: unknown node %2.").arg(li).arg(from));
        if (to != QLatin1String("out") && !nodeType.contains(to))
            return bad(QStringLiteral("link %1: unknown node %2.").arg(li).arg(to));
        const QString toType = to == QLatin1String("out") ? QString() : nodeType.value(to);
        if (!between.isEmpty() && (from == between) != (to == QLatin1String("out")))
            return bad(QStringLiteral("link %1: the between node %2 is the last one: it alone goes to out, and nowhere else.").arg(li).arg(between));
        if (toType == QLatin1String("media")) return bad(QStringLiteral("link %1: a media node has no input.").arg(li));
        if (l.contains(QStringLiteral("fromPort"))) {
            const QJsonValue fv = l.value(QStringLiteral("fromPort"));
            const double d = fv.toDouble(-1);
            if (nodeType.value(from) != QLatin1String("splitter"))
                return bad(QStringLiteral("link %1: only a splitter has more than one output (fromPort).").arg(li));
            if (!fv.isDouble() || (d != 0 && d != 1 && d != 2))
                return bad(QStringLiteral("link %1: fromPort must be 0 (red), 1 (green) or 2 (blue).").arg(li));
        }
        if (toType == QLatin1String("combiner") && port > 2)
            return bad(QStringLiteral("link %1: a combiner has the inputs 0 (red), 1 (green) and 2 (blue).").arg(li));
        const bool toMixer = toType == QLatin1String("parallel") || toType == QLatin1String("layer")
                             || toType == QLatin1String("combiner");
        if (!toMixer && port != 0)
            return bad(QStringLiteral("link %1: %2 has one input (port 0).").arg(li).arg(to));
        const QString key = to + QLatin1Char('#') + QString::number(port);
        if (takenPorts.contains(key))
            return bad(QStringLiteral("link %1: port %2 of %3 already has a link (one link per input).").arg(li).arg(port).arg(to));
        takenPorts.insert(key);
        if (from != QLatin1String("src") && to != QLatin1String("out")) inputsOf[to].append(from);
    }
    const QString keyError = checkGradeKeys(g, nodeType, inputsOf);
    if (!keyError.isEmpty()) return bad(keyError);
    // cycle check (DFS over the inputs, the picture's and the keys')
    QHash<QString, int> state;                   // 1 = on the stack, 2 = done
    std::function<bool(const QString &)> cyclic = [&](const QString &n) {
        const int st = state.value(n);
        if (st == 1) return true;
        if (st == 2) return false;
        state.insert(n, 1);
        for (const QString &f : inputsOf.value(n))
            if (cyclic(f)) return true;
        state.insert(n, 2);
        return false;
    };
    for (auto it = nodeType.constBegin(); it != nodeType.constEnd(); ++it)
        if (cyclic(it.key())) return bad(QStringLiteral("the links form a cycle through node %1.").arg(it.key()));
    return {};
}

} // namespace

QJsonObject EditCommands::checkEffectList(const QJsonArray &effects)
{
    QSet<QString> ids;
    int grades = 0;
    for (const QJsonValue &v : effects) {
        const QJsonObject e = v.toObject();
        if (!v.isObject() || e.value(QStringLiteral("type")).toString().isEmpty())
            return error(QStringLiteral("invalid_argument"), QStringLiteral("Every effect needs a type."));
        const QString id = e.value(QStringLiteral("id")).toString();
        if (!id.isEmpty() && ids.contains(id))
            return error(QStringLiteral("invalid_argument"), QStringLiteral("Duplicate effect id %1").arg(id));
        ids.insert(id);
        if (ClipEffects::isGradeEntry(v)) {
            if (++grades > 1)
                return error(QStringLiteral("invalid_argument"), QStringLiteral("At most one grade entry per clip."));
            // Keyframed numbers: linear in between, so the smallest and the
            // largest value inside the range means all of them are.
            QJsonObject g;
            if (GradeKeys::hasKeys(e)) {
                const QString m = GradeKeys::check(e);
                if (!m.isEmpty()) return error(QStringLiteral("invalid_argument"), QStringLiteral("grade: ") + m);
                g = checkGradeEntry(GradeKeys::high(e));
                if (!g.isEmpty()) return g;
            }
            g = checkGradeEntry(GradeKeys::low(e));
            if (!g.isEmpty()) return g;
        }
    }
    return {};
}

QString EditCommands::effectMediaType(const QString &type) const
{
    for (const QJsonValue &cv : m_effectCatalog) {
        for (const QJsonValue &iv : cv.toObject().value(QStringLiteral("items")).toArray()) {
            const QJsonObject it = iv.toObject();
            if (it.value(QStringLiteral("type")).toString() == type)
                return it.value(QStringLiteral("mediaType")).toString();
        }
    }
    return {};
}

QList<EditCommands::Occupied> EditCommands::occupancyOf(const QJsonArray &clips, double fps)
{
    QList<Occupied> occ;
    for (const QJsonValue &v : clips) {
        const QJsonObject c = v.toObject();
        Occupied o;
        o.clipId = c.value(QStringLiteral("clipId")).toString();
        o.trackId = c.value(QStringLiteral("trackId")).toString();
        o.start = TimeFmt::frameOf(c.value(QStringLiteral("startTime")).toDouble(), fps);
        o.end = o.start + std::max<qint64>(1, TimeFmt::frameOf(c.value(QStringLiteral("durationSeconds")).toDouble(), fps));
        occ.append(o);
    }
    return occ;
}

// Which effects go to which new clip. explicit `effects`: routed by the type's
// media type (catalog; an entry's own mediaType wins); copyEffectsFromClipId:
// the source clip's entries, routed the same way (unknown types follow the
// source clip's track type). Every entry gets a FRESH id.
QJsonObject EditCommands::planEffects(const AddClipSpec &spec, const Snapshot &before, bool hasVideoClip,
                                      bool hasAudioClip, QVariantList *videoFx, QVariantList *audioFx,
                                      QJsonArray *warnings) const
{
    const bool copy = !spec.copyEffectsFromClipId.isEmpty();
    if (copy && spec.effectsGiven)
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("Give either effects or copyEffectsFromClipId, not both."));
    if (!copy && !spec.effectsGiven) return {};
    QJsonArray src;
    QString defaultMedia;
    if (copy) {
        const QJsonObject clip = before.clip(spec.copyEffectsFromClipId);
        if (clip.isEmpty())
            return error(QStringLiteral("not_found"),
                         QStringLiteral("No clip %1 to copy the effects from.").arg(spec.copyEffectsFromClipId));
        src = effectsOf(clip);
        defaultMedia = before.track(clip.value(QStringLiteral("trackId")).toString()).value(QStringLiteral("type")).toString();
    } else {
        QJsonObject e = checkEffectList(spec.effects);
        if (!e.isEmpty()) return e;
        src = spec.effects;
    }
    int skippedVideo = 0, skippedAudio = 0;
    // A new clip's grade is the Colour tab's to make (TimelinePanel.setClipEffects()
    // would drop it anyway); copyEffectsFromClipId never has one (effectsOf()).
    if (!ClipEffects::gradeOf(src).isEmpty()) {
        warnings->append(QStringLiteral("The grade entry was not written: grades are edited in the Colour tab."));
        src = ClipEffects::listEffects(src);
    }
    for (const QJsonValue &v : std::as_const(src)) {
        QJsonObject fx = v.toObject();
        const QString type = fx.value(QStringLiteral("type")).toString();
        if (type.isEmpty()) continue;   // a corrupt entry of the source clip
        QString media = fx.value(QStringLiteral("mediaType")).toString();
        fx.remove(QStringLiteral("mediaType"));
        if (media.isEmpty()) media = effectMediaType(type);
        if (media.isEmpty()) media = copy ? defaultMedia : QString();
        if (media.isEmpty()) {
            if (!m_effectCatalog.isEmpty())
                return error(QStringLiteral("invalid_argument"),
                             QStringLiteral("Unknown effect type \"%1\" (list_effect_types lists the types).").arg(type));
            media = QStringLiteral("video");   // no catalog handed over: assume a video effect
        }
        fx.insert(QStringLiteral("id"), freshEffectId());
        if (media == QLatin1String("audio")) {
            if (hasAudioClip) audioFx->append(fx.toVariantMap());
            else ++skippedAudio;
        } else {
            if (hasVideoClip) videoFx->append(fx.toVariantMap());
            else ++skippedVideo;
        }
    }
    if (skippedVideo > 0)
        warnings->append(QStringLiteral("%1 video effect(s) skipped: the new clip is audio only.").arg(skippedVideo));
    if (skippedAudio > 0)
        warnings->append(QStringLiteral("%1 audio effect(s) skipped: no audio clip is created for this item.")
                             .arg(skippedAudio));
    return {};
}

QJsonObject EditCommands::planAddClip(const AddClipSpec &spec, const Snapshot &before, const QList<Occupied> &existing,
                                      QList<Occupied> *batch, int itemIndex, PlannedClip *out) const
{
    const double fps = spec.fps > 0 ? spec.fps : 30.0;
    const QJsonObject mainTrack = before.track(spec.trackId);
    if (mainTrack.isEmpty())
        return error(QStringLiteral("not_found"), QStringLiteral("No track %1").arg(spec.trackId));
    const QString mainType = mainTrack.value(QStringLiteral("type")).toString();
    QJsonArray warnings;

    // Which tracks get a clip: the main one, plus the linked audio track for
    // video media whose audio is placed too (what the drop does).
    QString videoTrack = spec.trackId, audioTrack;   // audioTrack "" = no linked audio clip
    QString effType = mainType;                      // type of the track the main clip lands on
    if (spec.isTitle) {
        if (mainType != QLatin1String("video"))
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("A title goes on a video track; %1 is an audio track.").arg(spec.trackId));
    } else if (!spec.hasVideo || !spec.placeVideo) {
        // Only an audio part is placed: audio-only media, or video media with video:false.
        if (!spec.hasVideo && mainType != QLatin1String("audio"))
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("The media is audio only; use an audio track, not %1.").arg(spec.trackId));
        if (mainType == QLatin1String("audio")) {
            if (!spec.audioTrackId.isEmpty())
                warnings.append(QStringLiteral("audioTrackId ignored: only the audio is placed and it goes to trackId."));
        } else {
            // video:false on a video track: the audio-only clip goes to
            // audioTrackId, else the matching A track - never another one.
            QString at = spec.audioTrackId;
            if (at.isEmpty()) {
                if (spec.trackId.startsWith(QLatin1Char('V')))
                    at = QStringLiteral("A") + spec.trackId.mid(1);
                if (before.trackRow(at) < 0)
                    return error(QStringLiteral("invalid_argument"),
                                 QStringLiteral("video:false places only the audio, but there is no audio track %1 "
                                                "matching %2; give an audio track as trackId or audioTrackId.")
                                     .arg(at.isEmpty() ? QStringLiteral("(none)") : at, spec.trackId));
            }
            const QJsonObject atTrack = before.track(at);
            if (atTrack.isEmpty())
                return error(QStringLiteral("not_found"), QStringLiteral("No track %1").arg(at));
            if (atTrack.value(QStringLiteral("type")).toString() != QLatin1String("audio"))
                return error(QStringLiteral("invalid_argument"),
                             QStringLiteral("audioTrackId %1 is not an audio track.").arg(at));
            videoTrack = at;
            effType = QStringLiteral("audio");
        }
    } else if (mainType == QLatin1String("audio")) {
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("%1 is an audio track but the video part is placed; use a video track (its audio "
                                    "part follows on the matching audio track), or pass video:false to place only "
                                    "the audio.").arg(spec.trackId));
    } else {
        if (spec.placeAudio && spec.hasAudio) {
            QString at = spec.audioTrackId;
            if (at.isEmpty()) {
                // Same pairing as the drop (getCorrespondingAudioTrack), but
                // WITHOUT its "first audio track" fallback: never silently another track.
                if (spec.trackId.startsWith(QLatin1Char('V')))
                    at = QStringLiteral("A") + spec.trackId.mid(1);
                if (before.trackRow(at) < 0)
                    return error(QStringLiteral("invalid_argument"),
                                 QStringLiteral("The media has audio but there is no audio track %1 matching %2; give "
                                                "audioTrackId, add the track first, or pass audio:false.")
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
            warnings.append(spec.hasAudio ? QStringLiteral("audioTrackId ignored: audio:false places no audio.")
                                          : QStringLiteral("audioTrackId ignored: the media has no audio."));
        }
    }
    const QString mainTrackId = videoTrack;

    QStringList involved{mainTrackId};
    if (!audioTrack.isEmpty()) involved << audioTrack;
    for (const QString &t : std::as_const(involved)) {
        if (before.track(t).value(QStringLiteral("locked")).toBool())
            return error(QStringLiteral("track_locked"), QStringLiteral("Track %1 is locked.").arg(t),
                         QJsonObject{{QStringLiteral("trackId"), t}});
    }
    if (spec.startFrame < 0 || spec.durationFrames < 1)
        return error(QStringLiteral("invalid_argument"), QStringLiteral("start must be >= 0 and the duration > 0."));

    // Effects (validated before anything is placed).
    const bool hasVideoClip = spec.isTitle || effType != QLatin1String("audio");
    const bool hasAudioClip = effType == QLatin1String("audio") ? !spec.isTitle : !audioTrack.isEmpty();
    QVariantList videoFx, audioFx;
    QJsonObject fe = planEffects(spec, before, hasVideoClip, hasAudioClip, &videoFx, &audioFx, &warnings);
    if (!fe.isEmpty()) return fe;

    // Empty space only: nothing on any involved track may overlap [start, end).
    // Existing clips and the earlier items of a batch both count.
    const qint64 s = spec.startFrame, e = spec.startFrame + spec.durationFrames;
    QList<Occupied> occ;
    for (const Occupied &o : existing)
        if (involved.contains(o.trackId)) occ.append(o);
    for (const Occupied &o : *batch)
        if (involved.contains(o.trackId)) occ.append(o);
    std::sort(occ.begin(), occ.end(), [](const Occupied &a, const Occupied &b) { return a.start < b.start; });
    QJsonArray conflictIds, conflicts, conflictItems;
    for (const Occupied &o : std::as_const(occ)) {
        if (o.start < e && o.end > s) {
            QJsonObject c{{QStringLiteral("trackId"), o.trackId}};
            if (o.item >= 0) {
                c.insert(QStringLiteral("item"), o.item);   // an earlier item of this batch
                if (!conflictItems.contains(o.item)) conflictItems.append(o.item);
            } else {
                c.insert(QStringLiteral("clipId"), o.clipId);
                conflictIds.append(o.clipId);
            }
            const QJsonObject st = frameTimes(o.start, fps, QStringLiteral("start")), en = frameTimes(o.end, fps, QStringLiteral("end"));
            for (auto it = st.begin(); it != st.end(); ++it) c.insert(it.key(), it.value());
            for (auto it = en.begin(); it != en.end(); ++it) c.insert(it.key(), it.value());
            conflicts.append(c);
        }
    }
    if (!conflicts.isEmpty()) {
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
            gap.insert(QStringLiteral("length_s"), TimeFmt::round6(TimeFmt::secondsOfFrame(gapEnd - gapStart, fps)));
        } else {
            gap.insert(QStringLiteral("end_s"), QJsonValue(QJsonValue::Null));
            gap.insert(QStringLiteral("length_s"), QJsonValue(QJsonValue::Null));
        }
        QJsonObject details{{QStringLiteral("clipIds"), conflictIds},
                            {QStringLiteral("conflicts"), conflicts},
                            {QStringLiteral("tracks"), QJsonArray::fromStringList(involved)},
                            {QStringLiteral("freeGap"), gap},
                            {QStringLiteral("nextFitStart"), frameTimes(cursor, fps, QStringLiteral("start"))}};
        if (itemIndex >= 0) details.insert(QStringLiteral("batchItems"), conflictItems);
        return error(QStringLiteral("overlap"),
                     QStringLiteral("The space is not empty: %1 overlap(s) on %2. %3 only places into empty "
                                    "space; use details.nextFitStart, or free the space first.")
                         .arg(conflicts.size()).arg(involved.join(QLatin1Char('/')),
                                                    itemIndex >= 0 ? QStringLiteral("add_clips") : QStringLiteral("add_clip")),
                     details);
    }

    Occupied mine;
    mine.start = s;
    mine.end = e;
    mine.item = itemIndex >= 0 ? itemIndex : 0;
    for (const QString &t : std::as_const(involved)) {
        mine.trackId = t;
        batch->append(mine);
    }

    QVariantMap o;
    o.insert(QStringLiteral("sourceItemId"), spec.binItemId);
    o.insert(QStringLiteral("itemName"), spec.itemName);
    o.insert(QStringLiteral("itemPath"), spec.itemPath);
    o.insert(QStringLiteral("clipKind"), spec.isTitle ? QStringLiteral("title")
                                         : spec.timelineRef.isEmpty() ? QString() : QStringLiteral("timeline"));
    if (!spec.timelineRef.isEmpty()) {
        o.insert(QStringLiteral("timelineRef"), spec.timelineRef);
        o.insert(QStringLiteral("nestedLength"), spec.nestedLength);
    }
    o.insert(QStringLiteral("titleParams"), spec.titleParams);
    o.insert(QStringLiteral("videoTrackId"), videoTrack);
    o.insert(QStringLiteral("audioTrackId"), audioTrack);
    o.insert(QStringLiteral("startTime"), TimeFmt::secondsOfFrame(spec.startFrame, fps));
    o.insert(QStringLiteral("durationSeconds"), double(spec.durationFrames) / fps);
    o.insert(QStringLiteral("sourceOffset"), TimeFmt::secondsOfFrame(spec.inPointFrame, fps));
    o.insert(QStringLiteral("hasAudio"), spec.hasAudio);
    o.insert(QStringLiteral("hasVideo"), spec.hasVideo);
    if (!videoFx.isEmpty()) o.insert(QStringLiteral("videoEffects"), videoFx);
    if (!audioFx.isEmpty()) o.insert(QStringLiteral("audioEffects"), audioFx);
    out->options = o;
    out->mainType = effType;
    out->mainTrack = mainTrackId;
    out->audioTrack = audioTrack;
    out->warnings = warnings;
    return {};
}

namespace {

// The per-clip part of a placeBinClip() return value as JSON.
QJsonObject placedJson(const QVariantMap &rm, bool audioOnlyTrack, const QString &mainTrackId, const QString &audioTrack)
{
    const QString audioClipId = rm.value(QStringLiteral("audioClipId")).toString();
    QJsonObject o;
    o.insert(QStringLiteral("videoClipId"), nullIfEmpty(rm.value(QStringLiteral("videoClipId")).toString()));
    o.insert(QStringLiteral("audioClipId"), nullIfEmpty(audioClipId));
    o.insert(QStringLiteral("audioTrackId"),
             audioClipId.isEmpty() ? QJsonValue(QJsonValue::Null)
                                   : QJsonValue(audioOnlyTrack ? mainTrackId : audioTrack));
    QJsonArray fx;
    for (const QVariant &v : rm.value(QStringLiteral("effects")).toList()) {
        const QVariantMap m = v.toMap();
        fx.append(QJsonObject{{QStringLiteral("clipId"), m.value(QStringLiteral("clipId")).toString()},
                              {QStringLiteral("effectId"), m.value(QStringLiteral("effectId")).toString()},
                              {QStringLiteral("type"), m.value(QStringLiteral("type")).toString()},
                              {QStringLiteral("isDefaultFit"), m.value(QStringLiteral("isDefaultFit")).toBool()}});
    }
    o.insert(QStringLiteral("effects"), fx);
    return o;
}

} // namespace

QJsonObject EditCommands::addClip(const AddClipSpec &spec, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const double fps = spec.fps > 0 ? spec.fps : 30.0;
    const Snapshot before = snapshot();
    QList<Occupied> batch;
    PlannedClip plan;
    QJsonObject pe = planAddClip(spec, before, occupancyOf(before.clips, fps), &batch, -1, &plan);
    if (!pe.isEmpty()) return pe;

    QVariant ret;
    QJsonObject res = run("placeBinClip", {plan.options}, ctx, before, &ret);
    if (!res.value(QStringLiteral("ok")).toBool()) return res;
    const QJsonObject placed = placedJson(plain(ret).toMap(), plan.mainType == QLatin1String("audio"), plan.mainTrack,
                                          plan.audioTrack);
    for (auto it = placed.begin(); it != placed.end(); ++it) res.insert(it.key(), it.value());
    QJsonArray w = res.value(QStringLiteral("warnings")).toArray();
    for (const QJsonValue &x : std::as_const(plan.warnings)) w.append(x);
    res.insert(QStringLiteral("warnings"), w);
    return res;
}

QJsonObject EditCommands::addClips(const QList<AddClipSpec> &specs, const EditContext &ctx)
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (specs.isEmpty())
        return error(QStringLiteral("invalid_argument"), QStringLiteral("clips is empty."));
    const Snapshot before = snapshot();
    const double fps = specs.first().fps > 0 ? specs.first().fps : 30.0;
    const QList<Occupied> existing = occupancyOf(before.clips, fps);
    QList<Occupied> batch;
    QList<PlannedClip> plans;
    QVariantList options;
    for (int i = 0; i < specs.size(); ++i) {
        PlannedClip plan;
        const QJsonObject pe = planAddClip(specs.at(i), before, existing, &batch, i, &plan);
        if (!pe.isEmpty()) return withItem(pe, i);
        plans.append(plan);
        options.append(plan.options);
    }

    QVariant ret;
    QJsonObject res = run("placeBinClips", {QVariant(options)}, ctx, before, &ret);
    if (!res.value(QStringLiteral("ok")).toBool()) return res;
    const QVariantList placed = plain(ret).toList();
    QJsonArray items;
    for (int i = 0; i < plans.size(); ++i) {
        QJsonObject it = placedJson(i < placed.size() ? placed.at(i).toMap() : QVariantMap(),
                                    plans.at(i).mainType == QLatin1String("audio"), plans.at(i).mainTrack,
                                    plans.at(i).audioTrack);
        it.insert(QStringLiteral("warnings"), plans.at(i).warnings);
        items.append(it);
    }
    res.insert(QStringLiteral("items"), items);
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
    for (const QString &id : std::as_const(ids)) {
        if (before.track(id).value(QStringLiteral("locked")).toBool())
            return error(QStringLiteral("track_locked"), QStringLiteral("Track %1 is locked.").arg(id),
                         QJsonObject{{QStringLiteral("trackId"), id}});
    }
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
    } else if (property == QLatin1String("locked")) {
        if (!(e = needBool()).isEmpty()) return e;
        fn = "setTrackLocked"; args = {trackId, value.toBool()};
    } else if (property == QLatin1String("name")) {
        if (!value.isString()) return error(QStringLiteral("invalid_argument"), QStringLiteral("name must be a text."));
        fn = "renameTrack"; args = {trackId, value.toString().trimmed()};
    } else {
        return error(QStringLiteral("invalid_argument"),
                     QStringLiteral("Unknown track property %1 (volume, pan, muted, solo, hidden, locked, name).").arg(property));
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
    const qint64 revBefore = us->revision();
    const Snapshot before = snapshot();
    QJsonObject res = run(isUndo ? "undo" : "redo", {}, ctx, before);
    // A timeline size / rate / fitting step, or a move in the bin, may leave every clip as it was.
    if (us->revision() != revBefore && !res.value(QStringLiteral("applied")).toBool()) {
        res.insert(QStringLiteral("applied"), true);
        emit edited(res, ctx.source, ctx.clientName);
    }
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

QJsonObject EditCommands::setPlayback(bool play)
{
    const QString reason = busyReason();
    if (reason == QLatin1String("no_timeline") || reason == QLatin1String("no_project"))
        return error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    QObject *eng = timelineEngine();
    if (!eng) return error(QStringLiteral("no_project"), QStringLiteral("No timeline engine."));
    // The Play button is disabled during a rebuild too; pausing is always allowed.
    if (play && (eng->property("reloadingAssets").toBool() || reason == QLatin1String("project_loading")
                 || reason == QLatin1String("undo_restore_in_progress")))
        return error(QStringLiteral("busy"), QStringLiteral("The timeline is being rebuilt; try again shortly."),
                     QJsonObject{{QStringLiteral("reason"), reason}, {QStringLiteral("retryAfterMs"), 500}});
    const bool was = eng->property("playing").toBool();
    if (was != play && !QMetaObject::invokeMethod(eng, play ? "play" : "pause", Qt::DirectConnection))
        return error(QStringLiteral("engine_error"), QStringLiteral("The playback could not be switched"));
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("wasPlaying"), was},
                       {QStringLiteral("playing"), eng->property("playing").toBool()}};
}

// ---------------------------------------------------------------- keyframes

namespace {

struct Kf {
    double t = 0;   // clip media time (s)
    double v = 0;
    bool hold = false;   // a grade's static keyframe
};

QJsonObject storedKf(const Kf &k)
{
    QJsonObject o{{QStringLiteral("t"), k.t}, {QStringLiteral("v"), k.v}};
    if (k.hold) o.insert(QStringLiteral("hold"), true);
    return o;
}

// The id the keyframe tools address a clip's grade by. Its params are the
// numbers of all nodes, named "<node id>/<param>" (GradeKeys.h).
constexpr QLatin1String kGradeTarget("grade");

QList<Kf> parseKf(const QJsonValue &v)
{
    QList<Kf> out;
    for (const QJsonValue &k : v.toObject().value(QStringLiteral("kf")).toArray()) {
        const QJsonObject o = k.toObject();
        out.append(Kf{o.value(QStringLiteral("t")).toDouble(), o.value(QStringLiteral("v")).toDouble(),
                      o.value(QStringLiteral("hold")).toBool()});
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
    if (effectId == kGradeTarget) {
        const QJsonObject g = ClipEffects::gradeOf(
            QJsonDocument::fromJson(clip.value(QStringLiteral("effects")).toString().toUtf8()).array());
        if (!g.isEmpty())
            return QJsonObject{{QStringLiteral("id"), kGradeTarget}, {QStringLiteral("type"), kGradeTarget},
                               {QStringLiteral("params"), GradeKeys::numbers(g)}, {QStringLiteral("entry"), g}};
    }
    return {};
}

// Timing of one clip on the timeline (all seconds).
struct ClipTime {
    double start = 0, dur = 0, src = 0, speed = 1;
    double fps = 30;
    qint64 startFrame() const { return TimeFmt::frameOf(start, fps); }
    qint64 endFrame() const { return TimeFmt::frameOf(start + dur, fps); }
    double timelineOf(double mediaT) const { return start + (mediaT - src) / speed; }
    double mediaOf(double timelineT) const { return src + (timelineT - start) * speed; }
    qint64 frameOfMedia(double mediaT) const { return TimeFmt::frameOf(timelineOf(mediaT), fps); }
};

ClipTime clipTime(const QJsonObject &c, double fps)
{
    ClipTime ct;
    ct.start = c.value(QStringLiteral("startTime")).toDouble();
    ct.dur = c.value(QStringLiteral("durationSeconds")).toDouble();
    ct.src = c.value(QStringLiteral("sourceOffset")).toDouble();
    ct.speed = c.value(QStringLiteral("speed")).toDouble(1.0);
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
    if (k.hold) o.insert(QStringLiteral("hold"), true);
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
    *clip = effectId == kGradeTarget ? s.graded(clipId) : s.clip(clipId);
    if (clip->isEmpty()) return error(QStringLiteral("not_found"), QStringLiteral("No clip %1").arg(clipId));
    *effect = effectOf(*clip, effectId);
    if (effect->isEmpty()) {
        QStringList ids;
        for (const QJsonValue &v : effectsOf(*clip))
            ids << QStringLiteral("%1 (%2)").arg(v.toObject().value(QStringLiteral("id")).toString(),
                                               v.toObject().value(QStringLiteral("type")).toString());
        if (effectId == kGradeTarget)
            return error(QStringLiteral("not_found"), QStringLiteral("Clip %1 has no grade (set_clip_grade makes one).").arg(clipId));
        return error(QStringLiteral("not_found"),
                     QStringLiteral("Clip %1 has no effect %2 (its effects: %3). Effect ids come from get_clip.")
                         .arg(clipId, effectId, ids.isEmpty() ? QStringLiteral("none") : ids.join(QStringLiteral(", "))));
    }
    if (param.isEmpty()) return {};
    const QString type = effect->value(QStringLiteral("type")).toString();
    if (type == kGradeTarget) return {};      // the path and the range are checked when it is written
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
    if (effectId == kGradeTarget) {
        QJsonObject clip, effect;
        const QJsonObject e = keyframeTarget(before, clipId, effectId, param, &clip, &effect);
        if (!e.isEmpty()) return e;
        if (effect.value(QStringLiteral("type")).toString() == kGradeTarget) {
            QJsonObject g = effect.value(QStringLiteral("entry")).toObject();
            const QString bad = GradeKeys::setNumber(&g, param, value);
            if (!bad.isEmpty()) return error(QStringLiteral("invalid_argument"), bad);
            const QJsonObject refused = checkEffectList(QJsonArray{g});
            if (!refused.isEmpty()) return refused;
            return run("setClipGrade", {clipId, g.toVariantMap(), label}, ctx, before);
        }
    }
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
    if (const QJsonObject l = lockedError(before, {clipId}); !l.isEmpty()) return l;
    const QString type = effect.value(QStringLiteral("type")).toString();
    const EffectParamInfo::Info *info = EffectParamInfo::find(type, param);
    const ClipTime ct = clipTime(clip, fps);
    const QJsonValue current = effect.value(QStringLiteral("params")).toObject().value(param);

    // Resolve + validate every new point (timeline frame grid).
    struct Wanted { qint64 first; double second; bool hold; };
    QList<Wanted> wanted;   // frame, value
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
        if (p.hold && type != kGradeTarget)
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("keyframes[%1].hold: only the keyframes of a grade can hold their value.").arg(i));
        if (!std::isfinite(p.value) || (info && (p.value < info->from || p.value > info->to)))
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("keyframes[%1].value %2 is outside %3.%4's range %5 .. %6 (%7).")
                             .arg(i).arg(p.value).arg(type, param).arg(info->from).arg(info->to)
                             .arg(QString::fromUtf8(info->unit)));
        for (const auto &w : std::as_const(wanted))
            if (w.first == frame)
                return error(QStringLiteral("invalid_argument"),
                             QStringLiteral("Two keyframes at the same frame %1 (%2).")
                                 .arg(frame).arg(TimeFmt::timecodeOfFrame(frame, fps)));
        wanted.append({frame, p.value, p.hold});
    }

    QList<Kf> list = (isAnimated(current) && !replace) ? parseKf(current) : QList<Kf>();
    QJsonArray setOut;
    for (const auto &w : std::as_const(wanted)) {
        const double tl = TimeFmt::secondsOfFrame(w.first, fps);
        const Kf k{ct.mediaOf(tl), w.second, w.hold};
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
        kfArr.append(storedKf(k));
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
    if (const QJsonObject l = lockedError(before, {clipId}); !l.isEmpty()) return l;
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
        if (!std::isfinite(v) || (info && (v < info->from || v > info->to)))
            return error(QStringLiteral("invalid_argument"),
                         QStringLiteral("staticValue %1 is outside %2.%3's range %4 .. %5 (%6).")
                             .arg(v).arg(type, param).arg(info->from).arg(info->to).arg(QString::fromUtf8(info->unit)));
        newValue = v;
        label = QStringLiteral("Remove %1 animation").arg(param);
    } else {
        QJsonArray kfArr;
        for (const Kf &k : std::as_const(list))
            kfArr.append(storedKf(k));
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
