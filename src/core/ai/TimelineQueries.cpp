#include "TimelineQueries.h"
#include "BinItemJson.h"
#include "MediaColour.h"
#include "TimeArgs.h"
#include "TimeFmt.h"
#include "TimelineCompact.h"
#include "ToolRegistry.h"
#include "core/BackendManager.h"
#include "core/CacheManager.h"
#include "core/ClipEffects.h"
#include "core/FrameRate.h"
#include "core/ProjectBinModel.h"
#include "core/ProjectSettings.h"
#include "core/edit/EditCommands.h"
#include "core/edit/EffectParamInfo.h"

#include <QAbstractItemModel>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJSValue>
#include <QJsonDocument>
#include <QMetaObject>
#include <QDebug>
#include <QQmlEngine>
#include <QSet>
#include <QUrl>
#include <QVariant>

#include <algorithm>
#include <functional>
#include <cmath>

namespace {

const double kEps = 1e-6;

QString localPath(const QString &p)
{
    if (p.startsWith(QLatin1String("file:"))) return QUrl(p).toLocalFile();
    return p;
}

QJsonValue strOrNull(const QString &s)
{
    return s.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(s);
}

QString qmlString(const QVariant &v)
{
    if (v.userType() == qMetaTypeId<QJSValue>()) return v.value<QJSValue>().toString();
    return v.toString();
}

QJsonArray parseArray(const QString &raw)
{
    if (raw.isEmpty()) return {};
    return QJsonDocument::fromJson(raw.toUtf8()).array();
}

QJsonValue parseObjectOrNull(const QString &raw)
{
    if (raw.isEmpty()) return QJsonValue::Null;
    const QJsonDocument d = QJsonDocument::fromJson(raw.toUtf8());
    return d.isObject() ? QJsonValue(d.object()) : QJsonValue(QJsonValue::Null);
}

double num(const QJsonObject &o, const char *k)
{
    return o.value(QLatin1String(k)).toDouble();
}

QString str(const QJsonObject &o, const char *k)
{
    return o.value(QLatin1String(k)).toString();
}

QJsonObject notFound(const QString &what)
{
    return EditCommands::error(QStringLiteral("not_found"), what);
}

QJsonObject invalid(const QString &what)
{
    return EditCommands::error(QStringLiteral("invalid_argument"), what);
}

// nextOffset for a page.
QJsonValue nextOffset(int offset, int returned, int total)
{
    return offset + returned < total ? QJsonValue(offset + returned) : QJsonValue(QJsonValue::Null);
}

} // namespace

// ---------------------------------------------------------------- model

struct TimelineQueries::Model {
    QHash<QString, QString> timelineNames;   // id -> name of every timeline; empty when no clip is one
    QJsonArray tracks;
    QJsonArray clips;
    QJsonArray grade;                 // of the whole timeline: [entry] or []
    qint64 revision = 0;
    double fps = 30;
    QHash<QString, int> trackIndex;          // trackId -> row
    QHash<QString, int> clipRow;             // clipId -> index in clips
    QHash<QString, QJsonObject> transOut;    // A clipId -> transition object
    QHash<QString, QString> transIn;         // B clipId -> A clipId
    QSet<QString> missingClips;              // engine/clipsModel mediaMissing
    QSet<QString> missingItems;              // bin MissingRole

    double start(const QJsonObject &c) const { return num(c, "startTime"); }
    double end(const QJsonObject &c) const { return num(c, "startTime") + num(c, "durationSeconds"); }
};

TimelineQueries::TimelineQueries(EditCommands *edit, QQmlEngine *engine, QObject *root)
    : m_edit(edit), m_engine(engine), m_root(root)
{
}

QObject *TimelineQueries::timelineEngine(QObject *root)
{
    if (!root) return nullptr;
    const QVariant v = root->property("timelineEngineRef");
    if (v.userType() == qMetaTypeId<QJSValue>()) return v.value<QJSValue>().toQObject();
    return v.value<QObject *>();
}

double TimelineQueries::projectFps(int *numOut, int *denOut)
{
    int n = 30, d = 1;
    if (!FrameRate::parse(ProjectSettings::value(QStringLiteral("project/fps"), QStringLiteral("30")).toString(), n, d)) {
        n = 30;
        d = 1;
    }
    if (numOut) *numOut = n;
    if (denOut) *denOut = d;
    return double(n) / double(d);
}

QJsonObject TimelineQueries::loadSpec(const QString &name)
{
    QFile f(QStringLiteral(":/ai/schemas/%1.json").arg(name));
    if (!f.open(QIODevice::ReadOnly)) {
        qWarning().noquote() << "TimelineQueries: no schema file for" << name;
        return {};
    }
    QJsonParseError err;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &err);
    if (!d.isObject()) qWarning().noquote() << "TimelineQueries: bad schema file for" << name << err.errorString();
    return d.object();
}

BackendManager *TimelineQueries::backend() const
{
    if (!m_engine) return nullptr;
    // Qt 6.4: the (uri, name) overload of singletonInstance is 6.5+.
    const int id = qmlTypeId("VideoEditor", 1, 0, "Backend");
    if (id < 0) return nullptr;
    return m_engine->singletonInstance<BackendManager *>(id);
}

QJsonObject TimelineQueries::guard() const
{
    const bool open = m_root && m_root->property("isProjectOpen").toBool();
    if (!open || !m_edit || !m_edit->timelinePanel())
        return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    const QString reason = m_edit->busyReason();
    // A project that is still loading / an undo restore in progress: the
    // model is incomplete. Anything else (drag, open dialog) does not
    // affect what a read sees.
    if (reason == QLatin1String("project_loading") || reason == QLatin1String("undo_restore_in_progress")
        || reason == QLatin1String("no_project"))
        return EditCommands::error(reason == QLatin1String("no_project") ? QStringLiteral("no_project")
                                                                        : QStringLiteral("busy"),
                                   QStringLiteral("The timeline is not readable right now (%1).").arg(reason),
                                   QJsonObject{{QStringLiteral("reason"), reason},
                                               {QStringLiteral("retryAfterMs"), 500}});
    return {};
}

TimelineQueries::Model TimelineQueries::model() const
{
    Model m;
    const QJsonObject st = m_edit->timelineState();
    m.tracks = st.value(QStringLiteral("tracks")).toArray();
    m.clips = st.value(QStringLiteral("clips")).toArray();
    m.grade = st.value(QStringLiteral("timelineGrade")).toArray();
    m.revision = m_edit->revision();
    m.fps = projectFps();
    for (int i = 0; i < m.tracks.size(); ++i) m.trackIndex.insert(str(m.tracks[i].toObject(), "trackId"), i);
    bool nested = false;
    for (int i = 0; i < m.clips.size(); ++i) {
        const QJsonObject c = m.clips[i].toObject();
        m.clipRow.insert(str(c, "clipId"), i);
        nested = nested || c.contains(QStringLiteral("timelineRef"));
    }
    if (nested) {       // (the list walks every timeline: only when it is needed)
        const QJsonObject l = m_edit->listTimelines();
        for (const QJsonValue &v : l.value(QStringLiteral("timelines")).toArray())
            m.timelineNames.insert(str(v.toObject(), "id"), str(v.toObject(), "name"));
        for (const QJsonValue &v : l.value(QStringLiteral("linked")).toArray())       // of other projects
            if (str(v.toObject(), "problem").isEmpty()) m.timelineNames.insert(str(v.toObject(), "id"), str(v.toObject(), "name"));
    }

    // Transitions live on their LEFT clip A (TimelinePanel.applyTransition):
    // overlap [end(A) - d, end(A)], cut at overlap start + transitionCutOffset.
    for (const QJsonValue &v : std::as_const(m.clips)) {
        const QJsonObject a = v.toObject();
        if (!a.value(QStringLiteral("hasTransition")).toBool()) continue;
        const QString aId = str(a, "clipId");
        const double d = num(a, "transitionDuration");
        const double endA = m.end(a);
        const double ovStart = endA - d;
        QString bId;
        const QString orig = str(a, "transitionOriginalBId");
        if (!orig.isEmpty() && m.clipRow.contains(orig)) {
            const QJsonObject b = m.clips[m.clipRow.value(orig)].toObject();
            if (str(b, "trackId") == str(a, "trackId") && m.start(b) >= m.start(a) - kEps && m.start(b) <= endA + kEps)
                bId = orig;
        }
        if (bId.isEmpty()) {
            double best = 1e300;
            for (const QJsonValue &w : std::as_const(m.clips)) {
                const QJsonObject b = w.toObject();
                if (str(b, "clipId") == aId || str(b, "trackId") != str(a, "trackId")) continue;
                if (m.start(b) < m.start(a) - kEps || m.start(b) >= endA - kEps) continue;
                const double dist = std::fabs(m.start(b) - ovStart);
                if (dist < best) { best = dist; bId = str(b, "clipId"); }
            }
        }
        const double cut = num(a, "transitionCutOffset");
        QJsonObject t{
            {QStringLiteral("transitionId"), aId},
            {QStringLiteral("trackId"), str(a, "trackId")},
            {QStringLiteral("fromClipId"), aId},
            {QStringLiteral("toClipId"), strOrNull(bId)},
            {QStringLiteral("type"), str(a, "transitionType")},
            {QStringLiteral("start_s"), ovStart},
            {QStringLiteral("duration_s"), d},
            {QStringLiteral("end_s"), endA},
            {QStringLiteral("cutOffset_s"), cut},
            {QStringLiteral("cut_s"), ovStart + cut},
            {QStringLiteral("start_tc"), TimeFmt::timecode(ovStart, m.fps)},
            {QStringLiteral("end_tc"), TimeFmt::timecode(endA, m.fps)},
        };
        // Wipe softness / direction, only when not the default (additive).
        if (num(a, "transitionBorder") > 0) t.insert(QStringLiteral("border"), int(num(a, "transitionBorder")));
        if (a.value(QStringLiteral("transitionInvert")).toBool()) t.insert(QStringLiteral("invert"), true);
        m.transOut.insert(aId, t);
        if (!bId.isEmpty()) m.transIn.insert(bId, aId);
    }

    // mediaMissing role of the clipsModel rows (set from the engine's
    // clipMediaMissing / cleared by MediaAvailability), not serialized.
    if (QObject *panel = m_edit->timelinePanel()) {
        auto *cm = qobject_cast<QAbstractItemModel *>(panel->property("clipsModel").value<QObject *>());
        if (cm) {
            int idRole = -1, missRole = -1;
            const QHash<int, QByteArray> roles = cm->roleNames();
            for (auto it = roles.begin(); it != roles.end(); ++it) {
                if (it.value() == "clipId") idRole = it.key();
                else if (it.value() == "mediaMissing") missRole = it.key();
            }
            if (idRole >= 0 && missRole >= 0) {
                for (int r = 0; r < cm->rowCount(); ++r) {
                    const QModelIndex ix = cm->index(r, 0);
                    if (cm->data(ix, missRole).toBool()) m.missingClips.insert(cm->data(ix, idRole).toString());
                }
            }
        }
    }
    if (BackendManager *b = backend()) {
        ProjectBinModel *bin = b->projectBinModel();
        std::function<void(const QModelIndex &)> walk = [&](const QModelIndex &parent) {
            for (int r = 0; r < bin->rowCount(parent); ++r) {
                const QModelIndex ix = bin->index(r, 0, parent);
                if (bin->data(ix, ProjectBinModel::SyntheticRole).toBool()) continue;
                if (bin->data(ix, ProjectBinModel::MissingRole).toBool())
                    m.missingItems.insert(bin->data(ix, ProjectBinModel::IdRole).toString());
                walk(ix);
            }
        };
        walk(QModelIndex());
    }
    return m;
}

// ---------------------------------------------------------------- clip JSON

// The clip's grade entry (Colour tab) as {enabled, nodes:[{id, type, enabled,
// [label], params}]}; null when the clip has none. The grade is NOT part of the
// effect list the tools show (ids / indexes of the list tools skip it).
static QJsonValue gradeJson(const QJsonObject &c)
{
    const QString raw = str(c, "effects");
    if (raw.isEmpty()) return QJsonValue(QJsonValue::Null);
    const QJsonObject g = ClipEffects::gradeOf(parseArray(raw));
    if (g.isEmpty()) return QJsonValue(QJsonValue::Null);
    QJsonArray nodes;
    for (const QJsonValue &nv : g.value(QStringLiteral("nodes")).toArray()) {
        const QJsonObject n = nv.toObject();
        QJsonObject o{{QStringLiteral("id"), str(n, "id")}, {QStringLiteral("type"), str(n, "type")},
                      {QStringLiteral("enabled"), n.contains(QStringLiteral("enabled")) ? n.value(QStringLiteral("enabled")).toBool() : true},
                      {QStringLiteral("params"), n.value(QStringLiteral("params")).toObject()}};
        if (!str(n, "label").isEmpty()) o.insert(QStringLiteral("label"), str(n, "label"));
        for (const char *k : {"x", "y"})
            if (n.value(QLatin1String(k)).isDouble()) o.insert(QLatin1String(k), n.value(QLatin1String(k)));
        if (n.value(QStringLiteral("locked")).toBool()) o.insert(QStringLiteral("locked"), true);
        if (!str(n, "color").isEmpty()) o.insert(QStringLiteral("color"), str(n, "color"));
        nodes.append(o);
    }
    QJsonObject out{{QStringLiteral("enabled"), g.contains(QStringLiteral("enabled")) ? g.value(QStringLiteral("enabled")).toBool() : true},
                    {QStringLiteral("nodes"), nodes}};
    if (g.value(QStringLiteral("links")).isArray()) {
        QJsonArray links;
        for (const QJsonValue &lv : g.value(QStringLiteral("links")).toArray()) {
            const QJsonObject l = lv.toObject();
            QJsonObject x{{QStringLiteral("from"), str(l, "from")}, {QStringLiteral("to"), str(l, "to")},
                          {QStringLiteral("port"), l.value(QStringLiteral("port")).toInt(0)}};
            if (const int f = l.value(QStringLiteral("fromPort")).toInt(0)) x.insert(QStringLiteral("fromPort"), f);
            links.append(x);
        }
        out.insert(QStringLiteral("links"), links);
    }
    for (const char *k : {"keyMixers", "keyLinks"}) {       // the key side, as stored
        const QJsonArray a = g.value(QLatin1String(k)).toArray();
        if (!a.isEmpty()) out.insert(QLatin1String(k), a);
    }
    return out;
}


// How fast the clip's media runs; stored only when it is not 1.
static double speedOf(const QJsonObject &c)
{
    return c.value(QStringLiteral("speed")).toDouble(1.0);
}

// fields empty = all list fields; full = get_clip (effects with params + title).
static QJsonObject clipJson(const QJsonObject &c, const TimelineQueries::Model &m,
                            const QSet<QString> &fields, bool effectParams, bool full)
{
    auto want = [&](const char *k) { return full || fields.isEmpty() || fields.contains(QLatin1String(k)); };
    const QString id = str(c, "clipId");
    const bool title = str(c, "clipKind") == QLatin1String("title");
    const QString inner = str(c, "timelineRef");      // another timeline as a clip
    const double s = m.start(c), d = num(c, "durationSeconds"), e = s + d;
    const double in = num(c, "sourceOffset");
    const qint64 sf = TimeFmt::frameOf(s, m.fps), ef = TimeFmt::frameOf(e, m.fps);

    QJsonObject o{{QStringLiteral("clipId"), id}};
    if (want("trackId")) o.insert(QStringLiteral("trackId"), str(c, "trackId"));
    if (want("kind")) o.insert(QStringLiteral("kind"), title ? QStringLiteral("title")
                                                             : inner.isEmpty() ? QStringLiteral("media") : QStringLiteral("timeline"));
    if (want("name")) o.insert(QStringLiteral("name"), m.timelineNames.value(inner, str(c, "itemName")));
    if (!inner.isEmpty() && want("timelineId")) o.insert(QStringLiteral("timelineId"), inner);
    if (want("sourceItemId")) o.insert(QStringLiteral("sourceItemId"), strOrNull(str(c, "sourceItemId")));
    if (want("sourcePath")) o.insert(QStringLiteral("sourcePath"), title ? QJsonValue(QJsonValue::Null)
                                                                          : strOrNull(localPath(str(c, "itemPath"))));
    if (want("start_s")) o.insert(QStringLiteral("start_s"), s);
    if (want("duration_s")) o.insert(QStringLiteral("duration_s"), d);
    if (want("end_s")) o.insert(QStringLiteral("end_s"), e);
    if (want("sourceIn_s")) o.insert(QStringLiteral("sourceIn_s"), in);
    if (want("sourceOut_s")) o.insert(QStringLiteral("sourceOut_s"), in + d * speedOf(c));
    if (want("speed")) o.insert(QStringLiteral("speed"), speedOf(c));
    if (want("startFrame")) o.insert(QStringLiteral("startFrame"), double(sf));
    if (want("durationFrames")) o.insert(QStringLiteral("durationFrames"), double(ef - sf));
    if (want("endFrame")) o.insert(QStringLiteral("endFrame"), double(ef));
    if (want("start_tc")) o.insert(QStringLiteral("start_tc"), TimeFmt::timecodeOfFrame(sf, m.fps));
    if (want("end_tc")) o.insert(QStringLiteral("end_tc"), TimeFmt::timecodeOfFrame(ef, m.fps));
    if (want("hasVideo")) o.insert(QStringLiteral("hasVideo"), c.value(QStringLiteral("hasVideo")).toBool());
    if (want("hasAudio")) o.insert(QStringLiteral("hasAudio"), c.value(QStringLiteral("hasAudio")).toBool());
    if (want("link")) {
        const bool linked = c.value(QStringLiteral("isLinked")).toBool() && !str(c, "linkedClipId").isEmpty();
        o.insert(QStringLiteral("link"), linked ? QJsonValue(QJsonObject{{QStringLiteral("groupId"), str(c, "linkGroupId")},
                                                                         {QStringLiteral("clipId"), str(c, "linkedClipId")}})
                                                : QJsonValue(QJsonValue::Null));
    }
    if (want("transitionOut")) {
        const auto it = m.transOut.constFind(id);
        QJsonValue v = QJsonValue::Null;
        if (it != m.transOut.constEnd()) {
            QJsonObject t = *it;
            for (const char *k : {"trackId", "fromClipId", "cut_s", "start_tc", "end_tc"}) t.remove(QLatin1String(k));
            v = t;
        }
        o.insert(QStringLiteral("transitionOut"), v);
    }
    if (want("transitionIn")) {
        const auto it = m.transIn.constFind(id);
        o.insert(QStringLiteral("transitionIn"),
                 it == m.transIn.constEnd() ? QJsonValue(QJsonValue::Null)
                                            : QJsonValue(QJsonObject{{QStringLiteral("transitionId"), *it},
                                                                     {QStringLiteral("fromClipId"), *it}}));
    }
    if (want("effects") || effectParams) {
        QJsonArray out;
        for (const QJsonValue &v : parseArray(str(c, "effects"))) {
            if (ClipEffects::isGradeEntry(v)) continue;     // shown as `grade` / `graded`
            const QJsonObject e = v.toObject();
            QJsonObject x = (full || effectParams) ? e : QJsonObject();
            x.insert(QStringLiteral("id"), str(e, "id"));
            x.insert(QStringLiteral("type"), str(e, "type"));
            x.insert(QStringLiteral("name"), str(e, "name").isEmpty() ? str(e, "type") : str(e, "name"));
            x.insert(QStringLiteral("enabled"), e.contains(QStringLiteral("enabled"))
                                                    ? e.value(QStringLiteral("enabled")).toBool() : true);
            if (full || effectParams) x.insert(QStringLiteral("params"), e.value(QStringLiteral("params")).toObject());
            out.append(x);
        }
        o.insert(QStringLiteral("effects"), out);
    }
    if (full) o.insert(QStringLiteral("grade"), gradeJson(c));
    else if (want("grade") && !gradeJson(c).isNull()) o.insert(QStringLiteral("graded"), true);
    if (full) o.insert(QStringLiteral("title"), title ? parseObjectOrNull(str(c, "titleParams")) : QJsonValue(QJsonValue::Null));
    if (want("status")) {
        const bool missing = !title && ((!inner.isEmpty() && !m.timelineNames.contains(inner)) || m.missingClips.contains(id)
                                        || (!str(c, "sourceItemId").isEmpty() && m.missingItems.contains(str(c, "sourceItemId"))));
        o.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("mediaMissing"), missing}});
    }
    return o;
}

// ---------------------------------------------------------------- tools

void TimelineQueries::registerTools(ToolRegistry *registry)
{
    struct Entry { const char *name; QJsonObject (TimelineQueries::*fn)(const QJsonObject &) const; };
    static const Entry entries[] = {
        {"get_project", &TimelineQueries::getProject},
        {"get_timeline", &TimelineQueries::getTimeline},
        {"list_timelines", &TimelineQueries::listTimelines},
        {"list_tracks", &TimelineQueries::listTracks},
        {"list_clips", &TimelineQueries::listClips},
        {"get_clip", &TimelineQueries::getClip},
        {"list_transitions", &TimelineQueries::listTransitions},
        {"list_bin_items", &TimelineQueries::listBinItems},
        {"get_bin_item", &TimelineQueries::getBinItem},
        {"list_effect_types", &TimelineQueries::listEffectTypes},
    };
    for (const Entry &e : entries) {
        const QJsonObject spec = loadSpec(QString::fromLatin1(e.name));
        if (spec.isEmpty()) continue;
        auto fn = e.fn;
        registry->registerReadTool(spec, [this, fn](const QJsonObject &args) { return (this->*fn)(args); });
    }
}

QJsonObject TimelineQueries::getProject(const QJsonObject &) const
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Model m = model();
    int n = 30, d = 1;
    const double fps = projectFps(&n, &d);
    double dur = 0;
    for (const QJsonValue &v : m.clips) dur = std::max(dur, m.end(v.toObject()));
    int nv = 0, na = 0;
    for (const QJsonValue &v : m.tracks) (str(v.toObject(), "type") == QLatin1String("audio") ? na : nv)++;

    auto ps = [](const char *k, const QVariant &def = QVariant()) {
        return ProjectSettings::value(QLatin1String(k), def);
    };
    auto dim = [&](const char *k) -> QJsonValue {
        bool ok = false;
        const int v = ps(k).toString().toInt(&ok);
        return ok && v > 0 ? QJsonValue(v) : QJsonValue(QJsonValue::Null);
    };
    const QString loc = ps("project/location").toString();
    const QString file = ps("project/fileName").toString();
    QObject *eng = timelineEngine(m_root);
    QVariant unsaved;
    if (m_root)
        QMetaObject::invokeMethod(m_root, "hasUnsavedChanges", Qt::DirectConnection, Q_RETURN_ARG(QVariant, unsaved));
    if (unsaved.userType() == qMetaTypeId<QJSValue>()) unsaved = unsaved.value<QJSValue>().toVariant();

    QJsonArray proxySets;
    if (const BackendManager *b = backend()) {
        const QVariantList sets = b->proxyVariants();
        for (const QVariant &v : sets)
            proxySets.append(QJsonObject{{QStringLiteral("resolution"), v.toMap().value(QStringLiteral("resolution")).toString()},
                                         {QStringLiteral("format"), v.toMap().value(QStringLiteral("format")).toString()}});
    }
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("revision"), double(m.revision)},
        {QStringLiteral("name"), ps("project/name").toString()},
        {QStringLiteral("file"), (loc.isEmpty() || file.isEmpty()) ? QString() : loc + QLatin1Char('/') + file},
        {QStringLiteral("location"), loc},
        {QStringLiteral("description"), ps("project/description").toString()},
        {QStringLiteral("fps"), fps},
        {QStringLiteral("fpsSetting"), ps("project/fps", QStringLiteral("auto")).toString()},
        {QStringLiteral("frameRate"), QJsonObject{{QStringLiteral("num"), n}, {QStringLiteral("den"), d}}},
        {QStringLiteral("width"), dim("project/width")},
        {QStringLiteral("height"), dim("project/height")},
        {QStringLiteral("duration_s"), dur},
        {QStringLiteral("durationFrames"), double(TimeFmt::frameOf(dur, fps))},
        {QStringLiteral("duration_tc"), TimeFmt::timecode(dur, fps)},
        {QStringLiteral("trackCounts"), QJsonObject{{QStringLiteral("video"), nv}, {QStringLiteral("audio"), na}}},
        {QStringLiteral("clipCount"), int(m.clips.size())},
        {QStringLiteral("proxy"), QJsonObject{
             {QStringLiteral("enabled"), ps("project/proxyEnabled", false).toBool()},
             {QStringLiteral("activeResolution"), ps("project/proxyActiveResolution", QStringLiteral("Original (no proxy)")).toString()},
             {QStringLiteral("targetResolution"), ps("project/proxyTargetResolution", QStringLiteral("960x540")).toString()},
             {QStringLiteral("format"), ps("project/proxyFormat", QStringLiteral("h264_intra")).toString()},
             {QStringLiteral("variants"), proxySets},
             {QStringLiteral("activeVariant"), ps("project/proxyActiveVariant", QString()).toString()}}},
        {QStringLiteral("decoder"), ps("project/decoder").toString()},
        {QStringLiteral("glTimeline"), eng ? eng->property("glMode").toBool() : false},
        {QStringLiteral("unsaved"), unsaved.toBool()},
    };
}

QJsonObject TimelineQueries::listTimelines(const QJsonObject &) const
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    if (!m_edit) return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open."));
    return m_edit->listTimelines();
}

QJsonObject TimelineQueries::listTracks(const QJsonObject &) const
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Model m = model();
    QHash<QString, int> count;
    QHash<QString, double> first, last;
    for (const QJsonValue &v : m.clips) {
        const QJsonObject c = v.toObject();
        const QString t = str(c, "trackId");
        if (!count.contains(t)) { first.insert(t, m.start(c)); last.insert(t, m.end(c)); }
        count[t]++;
        first[t] = std::min(first.value(t), m.start(c));
        last[t] = std::max(last.value(t), m.end(c));
    }
    QJsonArray out;
    for (int i = 0; i < m.tracks.size(); ++i) {
        const QJsonObject t = m.tracks[i].toObject();
        const QString id = str(t, "trackId");
        const bool any = count.contains(id);
        out.append(QJsonObject{
            {QStringLiteral("trackId"), id},
            {QStringLiteral("type"), str(t, "type")},
            {QStringLiteral("name"), str(t, "name")},
            {QStringLiteral("index"), i},
            {QStringLiteral("locked"), t.value(QStringLiteral("locked")).toBool()},
            {QStringLiteral("hidden"), t.value(QStringLiteral("hidden")).toBool()},
            {QStringLiteral("muted"), t.value(QStringLiteral("muted")).toBool()},
            {QStringLiteral("solo"), t.value(QStringLiteral("solo")).toBool()},
            {QStringLiteral("volume"), t.value(QStringLiteral("volume")).toDouble(1.0)},
            {QStringLiteral("pan"), t.value(QStringLiteral("pan")).toDouble(0.0)},
            {QStringLiteral("disabled"), t.value(QStringLiteral("disabled")).toBool()},
            {QStringLiteral("clipCount"), count.value(id)},
            {QStringLiteral("start_s"), any ? QJsonValue(first.value(id)) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("end_s"), any ? QJsonValue(last.value(id)) : QJsonValue(QJsonValue::Null)},
        });
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("revision"), double(m.revision)},
                       {QStringLiteral("tracks"), out}};
}

namespace {
struct Range {
    bool hasFrom = false, hasTo = false;
    double from = 0, to = 0;
    bool overlaps(double s, double e) const
    {
        if (hasFrom && !(e > from + kEps)) return false;
        if (hasTo && !(s < to - kEps)) return false;
        return true;
    }
};

// invalid_argument / not_found as {} when fine.
QJsonObject readRange(const QJsonObject &args, Range *r)
{
    r->hasFrom = args.contains(QStringLiteral("from_s"));
    r->hasTo = args.contains(QStringLiteral("to_s"));
    r->from = args.value(QStringLiteral("from_s")).toDouble();
    r->to = args.value(QStringLiteral("to_s")).toDouble();
    if (r->hasFrom && r->hasTo && r->to <= r->from)
        return invalid(QStringLiteral("to_s must be greater than from_s"));
    return {};
}
} // namespace

QJsonObject TimelineQueries::listClips(const QJsonObject &args) const
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    Range range;
    QJsonObject e = readRange(args, &range);
    if (!e.isEmpty()) return e;
    const Model m = model();

    const QString trackId = args.value(QStringLiteral("trackId")).toString();
    if (args.contains(QStringLiteral("trackId")) && !m.trackIndex.contains(trackId))
        return notFound(QStringLiteral("No track %1").arg(trackId));
    QSet<QString> ids;
    if (args.contains(QStringLiteral("clipIds"))) {
        QStringList unknown;
        for (const QJsonValue &v : args.value(QStringLiteral("clipIds")).toArray()) {
            if (!m.clipRow.contains(v.toString())) unknown << v.toString();
            ids.insert(v.toString());
        }
        if (!unknown.isEmpty())
            return EditCommands::error(QStringLiteral("not_found"),
                                       QStringLiteral("No clip %1").arg(unknown.join(QStringLiteral(", "))),
                                       QJsonObject{{QStringLiteral("clipIds"), QJsonArray::fromStringList(unknown)}});
    }
    QSet<QString> fields;
    bool effectParams = false;
    for (const QJsonValue &v : args.value(QStringLiteral("fields")).toArray()) {
        if (v.toString() == QLatin1String("effects.params")) { effectParams = true; fields.insert(QStringLiteral("effects")); }
        else fields.insert(v.toString());
    }
    const int offset = args.value(QStringLiteral("offset")).toInt(0);
    const int limit = args.value(QStringLiteral("limit")).toInt(200);

    QList<int> rows;
    for (int i = 0; i < m.clips.size(); ++i) {
        const QJsonObject c = m.clips[i].toObject();
        if (!trackId.isEmpty() && str(c, "trackId") != trackId) continue;
        if (!ids.isEmpty() && !ids.contains(str(c, "clipId"))) continue;
        if (!range.overlaps(m.start(c), m.end(c))) continue;
        rows << i;
    }
    std::sort(rows.begin(), rows.end(), [&](int a, int b) {
        const QJsonObject ca = m.clips[a].toObject(), cb = m.clips[b].toObject();
        if (std::fabs(m.start(ca) - m.start(cb)) > kEps) return m.start(ca) < m.start(cb);
        const int ta = m.trackIndex.value(str(ca, "trackId"), 1 << 20), tb = m.trackIndex.value(str(cb, "trackId"), 1 << 20);
        if (ta != tb) return ta < tb;
        return str(ca, "clipId") < str(cb, "clipId");
    });
    QJsonArray out;
    for (int i = offset; i < rows.size() && out.size() < limit; ++i)
        out.append(clipJson(m.clips[rows[i]].toObject(), m, fields, effectParams, false));
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("revision"), double(m.revision)},
        {QStringLiteral("fps"), m.fps},
        {QStringLiteral("total"), int(rows.size())},
        {QStringLiteral("offset"), offset},
        {QStringLiteral("nextOffset"), nextOffset(offset, int(out.size()), int(rows.size()))},
        {QStringLiteral("clips"), out},
    };
}

QJsonObject TimelineQueries::getClip(const QJsonObject &args) const
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const Model m = model();
    const QString id = args.value(QStringLiteral("clipId")).toString();
    if (!m.clipRow.contains(id)) return notFound(QStringLiteral("No clip %1").arg(id));
    QJsonObject clip = clipJson(m.clips[m.clipRow.value(id)].toObject(), m, {}, true, true);
    // The source media's colour facts + camera tags (null for titles / missing files).
    const QString mpath = localPath(str(m.clips[m.clipRow.value(id)].toObject(), "itemPath"));
    if (clip.value(QStringLiteral("kind")).toString() == QLatin1String("media") && !mpath.isEmpty()
        && !clip.value(QStringLiteral("status")).toObject().value(QStringLiteral("mediaMissing")).toBool()) {
        const QJsonObject mc = MediaColour::probe(mpath);
        clip.insert(QStringLiteral("sourceColour"), mc.value(QStringLiteral("colour")));
        clip.insert(QStringLiteral("sourceTags"), mc.value(QStringLiteral("tags")));
    } else {
        clip.insert(QStringLiteral("sourceColour"), QJsonValue(QJsonValue::Null));
        clip.insert(QStringLiteral("sourceTags"), QJsonValue(QJsonValue::Null));
    }
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("revision"), double(m.revision)},
        {QStringLiteral("fps"), m.fps},
        {QStringLiteral("clip"), clip},
    };
}

QJsonObject TimelineQueries::listTransitions(const QJsonObject &args) const
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    Range range;
    QJsonObject e = readRange(args, &range);
    if (!e.isEmpty()) return e;
    const Model m = model();
    const QString trackId = args.value(QStringLiteral("trackId")).toString();
    if (args.contains(QStringLiteral("trackId")) && !m.trackIndex.contains(trackId))
        return notFound(QStringLiteral("No track %1").arg(trackId));
    QList<QJsonObject> list;
    for (const QJsonObject &t : m.transOut) {
        if (!trackId.isEmpty() && str(t, "trackId") != trackId) continue;
        if (!range.overlaps(num(t, "start_s"), num(t, "end_s"))) continue;
        list << t;
    }
    std::sort(list.begin(), list.end(), [&](const QJsonObject &a, const QJsonObject &b) {
        if (std::fabs(num(a, "start_s") - num(b, "start_s")) > kEps) return num(a, "start_s") < num(b, "start_s");
        const int ta = m.trackIndex.value(str(a, "trackId")), tb = m.trackIndex.value(str(b, "trackId"));
        if (ta != tb) return ta < tb;
        return str(a, "transitionId") < str(b, "transitionId");
    });
    QJsonArray out;
    for (const QJsonObject &t : list) out.append(t);
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("revision"), double(m.revision)},
                       {QStringLiteral("transitions"), out}};
}

// ---------------------------------------------------------------- bin

namespace {

QJsonObject binItemJson(ProjectBinModel *bin, const QModelIndex &ix, const QJsonValue &parentId,
                        const QHash<QString, QStringList> &clipsByItem)
{
    // The shared shape (BinItemJson.h) + the clips that use the item.
    QJsonObject o = McpBin::itemJson(bin, ix, parentId);
    o.insert(QStringLiteral("usedByClips"),
             int(clipsByItem.value(bin->data(ix, ProjectBinModel::IdRole).toString()).size()));
    return o;
}

// clipId lists per bin item (sourceItemId; clips without one by path).
QHash<QString, QStringList> clipsByItem(ProjectBinModel *bin, const QJsonArray &clips)
{
    return McpBin::clipsByItem(bin, clips);
}

} // namespace

QJsonObject TimelineQueries::listBinItems(const QJsonObject &args) const
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    BackendManager *b = backend();
    if (!b) return EditCommands::error(QStringLiteral("engine_error"), QStringLiteral("Project bin not available."));
    ProjectBinModel *bin = b->projectBinModel();
    const QHash<QString, QStringList> used = clipsByItem(bin, m_edit->timelineState().value(QStringLiteral("clips")).toArray());
    const bool recursive = args.value(QStringLiteral("recursive")).toBool(true);
    const int offset = args.value(QStringLiteral("offset")).toInt(0);
    const int limit = args.value(QStringLiteral("limit")).toInt(500);

    QModelIndex start;
    if (args.contains(QStringLiteral("folderId"))) {
        const QString fid = args.value(QStringLiteral("folderId")).toString();
        start = bin->indexFromItemId(fid);
        if (!start.isValid()) return notFound(QStringLiteral("No bin item %1").arg(fid));
        if (!bin->data(start, ProjectBinModel::IsFolderRole).toBool())
            return invalid(QStringLiteral("%1 is not a folder").arg(fid));
    }

    QJsonArray all;
    // Pseudo groups ("Filesystem" / "Virtual") are not items: their
    // children are top level (parentId null).
    std::function<void(const QModelIndex &, bool)> walk = [&](const QModelIndex &parent, bool descend) {
        const bool parentIsItem = parent.isValid() && !bin->data(parent, ProjectBinModel::PseudoRole).toBool();
        const QJsonValue pid = parentIsItem ? QJsonValue(bin->data(parent, ProjectBinModel::IdRole).toString())
                                            : QJsonValue(QJsonValue::Null);
        for (int r = 0; r < bin->rowCount(parent); ++r) {
            const QModelIndex ix = bin->index(r, 0, parent);
            if (bin->data(ix, ProjectBinModel::SyntheticRole).toBool()) continue;
            if (bin->data(ix, ProjectBinModel::PseudoRole).toBool()) { walk(ix, true); continue; }
            all.append(binItemJson(bin, ix, pid, used));
            if (descend && bin->data(ix, ProjectBinModel::IsFolderRole).toBool()) walk(ix, recursive);
        }
    };
    walk(start, recursive || !start.isValid());
    if (!start.isValid() && !recursive) {
        // Top level only.
        QJsonArray top;
        for (const QJsonValue &v : all)
            if (v.toObject().value(QStringLiteral("parentId")).isNull()) top.append(v);
        all = top;
    }
    QJsonArray page;
    for (int i = offset; i < all.size() && page.size() < limit; ++i) page.append(all[i]);
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("total"), int(all.size())},
        {QStringLiteral("offset"), offset},
        {QStringLiteral("nextOffset"), nextOffset(offset, int(page.size()), int(all.size()))},
        {QStringLiteral("items"), page},
    };
}

QJsonObject TimelineQueries::getBinItem(const QJsonObject &args) const
{
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    BackendManager *b = backend();
    if (!b) return EditCommands::error(QStringLiteral("engine_error"), QStringLiteral("Project bin not available."));
    ProjectBinModel *bin = b->projectBinModel();
    const QString id = args.value(QStringLiteral("itemId")).toString();
    const QModelIndex ix = bin->indexFromItemId(id);
    if (!ix.isValid() || bin->data(ix, ProjectBinModel::PseudoRole).toBool())
        return notFound(QStringLiteral("No bin item %1").arg(id));
    const QHash<QString, QStringList> used = clipsByItem(bin, m_edit->timelineState().value(QStringLiteral("clips")).toArray());
    const QModelIndex parent = ix.parent();
    const bool parentIsItem = parent.isValid() && !bin->data(parent, ProjectBinModel::PseudoRole).toBool();
    QJsonObject o = binItemJson(bin, ix, parentIsItem ? QJsonValue(bin->data(parent, ProjectBinModel::IdRole).toString())
                                                      : QJsonValue(QJsonValue::Null), used);
    auto role = [&](int r) { return bin->data(ix, r).toString(); };
    const bool folder = bin->data(ix, ProjectBinModel::IsFolderRole).toBool();
    if (!folder) {
        o.insert(QStringLiteral("metadata"), QJsonObject{
            {QStringLiteral("duration"), role(ProjectBinModel::DurationRole)},
            {QStringLiteral("resolution"), role(ProjectBinModel::ResolutionRole)},
            {QStringLiteral("frameRate"), role(ProjectBinModel::FrameRateRole)},
            {QStringLiteral("aspectRatio"), role(ProjectBinModel::AspectRatioRole)},
            {QStringLiteral("videoCodec"), role(ProjectBinModel::VideoCodecRole)},
            {QStringLiteral("audioCodec"), role(ProjectBinModel::AudioCodecRole)},
            {QStringLiteral("bitrate"), role(ProjectBinModel::BitrateRole)},
            {QStringLiteral("encoder"), role(ProjectBinModel::EncoderRole)},
            {QStringLiteral("creationTime"), role(ProjectBinModel::CreationTimeRole)},
        });
        // Colour facts + camera tags, read through GStreamer discovery (cached per file).
        const QString fpath = McpBin::localPath(role(ProjectBinModel::PathRole));
        if (o.value(QStringLiteral("kind")).toString() == QLatin1String("file") && !fpath.isEmpty()
            && !bin->data(ix, ProjectBinModel::MissingRole).toBool()) {
            const QJsonObject mc = MediaColour::probe(fpath);
            o.insert(QStringLiteral("colour"), mc.value(QStringLiteral("colour")));
            const QJsonObject tags = mc.value(QStringLiteral("tags")).toObject();
            o.insert(QStringLiteral("tags"), tags);
            // metadata.creationTime / encoder come from the video stream's tags only; the
            // container's datetime / encoder tag fills them when those are empty.
            QJsonObject md = o.value(QStringLiteral("metadata")).toObject();
            for (const char *k : {"creationTime", "encoder"}) {
                const QString key = QString::fromLatin1(k);
                if (md.value(key).toString().isEmpty() && tags.value(key).isString())
                    md.insert(key, tags.value(key));
            }
            o.insert(QStringLiteral("metadata"), md);
        } else {
            o.insert(QStringLiteral("colour"), QJsonValue(QJsonValue::Null));
            o.insert(QStringLiteral("tags"), QJsonValue(QJsonValue::Null));
        }
        const QString proxyPath = role(ProjectBinModel::ProxyPathRole);
        CacheManager *cm = b->cacheManager();
        o.insert(QStringLiteral("proxy"), QJsonObject{
            {QStringLiteral("status"), role(ProjectBinModel::ProxyRole)},
            {QStringLiteral("path"), strOrNull(proxyPath)},
            {QStringLiteral("variants"), QJsonArray::fromStringList(cm ? cm->getProxyVariants(id) : QStringList())},
        });
    }
    o.insert(QStringLiteral("clips"), QJsonArray::fromStringList(used.value(id)));
    o.insert(QStringLiteral("title"), o.value(QStringLiteral("kind")).toString() == QLatin1String("title")
                                          ? parseObjectOrNull(role(ProjectBinModel::TitleParamsRole))
                                          : QJsonValue(QJsonValue::Null));
    QJsonArray children;
    for (int r = 0; folder && r < bin->rowCount(ix); ++r)
        if (!bin->data(bin->index(r, 0, ix), ProjectBinModel::SyntheticRole).toBool()) children.append(bin->data(bin->index(r, 0, ix), ProjectBinModel::IdRole).toString());
    o.insert(QStringLiteral("children"), children);
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("revision"), double(m_edit->revision())},
                       {QStringLiteral("item"), o}};
}

// ---------------------------------------------------------------- get_timeline

namespace {

using namespace TimelineCompact;

// Animated parameters ({kf:[{t,v}]}, t = clip media time) as {keyframes:
// count} or, with `full`, {keyframes: [[timelineTime, value], ...]}, at any
// depth (a grade's qualifier / windows / key). A keyframe that holds its value
// (grade only) has a third element "hold".
struct KeyRows { double start, src, speed, fps; Unit unit; bool full; };

QJsonValue compactKeys(const QJsonValue &v, const KeyRows &r)
{
    if (v.isArray()) {
        QJsonArray a = v.toArray();
        for (int i = 0; i < a.size(); ++i) a[i] = compactKeys(a.at(i), r);
        return a;
    }
    if (!v.isObject()) return v;
    QJsonObject o = v.toObject();
    if (!o.contains(QStringLiteral("kf"))) {
        for (auto it = o.begin(); it != o.end(); ++it) it.value() = compactKeys(it.value(), r);
        return o;
    }
    const QJsonArray kf = o.value(QStringLiteral("kf")).toArray();
    if (!r.full) return QJsonObject{{QStringLiteral("keyframes"), int(kf.size())}};
    QList<QJsonObject> pts;
    for (const QJsonValue &k : kf) pts.append(k.toObject());
    std::stable_sort(pts.begin(), pts.end(), [](const QJsonObject &a, const QJsonObject &b) {
        return a.value(QStringLiteral("t")).toDouble() < b.value(QStringLiteral("t")).toDouble();
    });
    QJsonArray arr;
    for (const QJsonObject &p : std::as_const(pts)) {
        QJsonArray row{timeValue(r.start + (p.value(QStringLiteral("t")).toDouble() - r.src) / r.speed, r.fps, r.unit),
                       p.value(QStringLiteral("v")).toDouble()};
        if (p.value(QStringLiteral("hold")).toBool()) row.append(QStringLiteral("hold"));
        arr.append(row);
    }
    return QJsonObject{{QStringLiteral("keyframes"), arr}};
}

// Effects of a clip as compact rows [id, type, enabled, params].
QJsonArray compactEffects(const QJsonObject &c, double fps, Unit unit, bool full)
{
    const QString raw = str(c, "effects");
    if (raw.isEmpty()) return {};
    const KeyRows rows{num(c, "startTime"), num(c, "sourceOffset"), speedOf(c), fps, unit, full};
    QJsonArray out;
    for (const QJsonValue &v : parseArray(raw)) {
        if (ClipEffects::isGradeEntry(v)) continue;         // see compactGrade()
        const QJsonObject e = v.toObject();
        const QJsonObject params = compactKeys(e.value(QStringLiteral("params")).toObject(), rows).toObject();
        QJsonArray row{str(e, "id"), str(e, "type"),
                       e.contains(QStringLiteral("enabled")) ? e.value(QStringLiteral("enabled")).toBool() : true};
        if (!params.isEmpty()) row.append(params);
        out.append(row);
    }
    return out;
}

// The clip's grade as {on, nodes: [[id, type, enabled, params], ...]} (same
// row shape as the effect rows); empty object when the clip has none.
QJsonObject compactGrade(const QJsonObject &c, double fps, Unit unit, bool full)
{
    const QJsonValue gv = gradeJson(c);
    if (gv.isNull()) return {};
    const QJsonObject g = gv.toObject();
    QJsonArray nodes;
    for (const QJsonValue &nv : g.value(QStringLiteral("nodes")).toArray()) {
        const QJsonObject n = nv.toObject();
        QJsonArray row{str(n, "id"), str(n, "type"), n.value(QStringLiteral("enabled")).toBool()};
        const QJsonObject p = compactKeys(n.value(QStringLiteral("params")),
                                          {num(c, "startTime"), num(c, "sourceOffset"), speedOf(c), fps, unit, full}).toObject();
        if (!p.isEmpty()) row.append(p);
        nodes.append(row);
    }
    QJsonObject out{{QStringLiteral("on"), g.value(QStringLiteral("enabled")).toBool()}, {QStringLiteral("nodes"), nodes}};
    if (g.contains(QStringLiteral("links"))) {
        QJsonArray links;
        for (const QJsonValue &lv : g.value(QStringLiteral("links")).toArray()) {
            const QJsonObject l = lv.toObject();
            QJsonArray row{str(l, "from"), str(l, "to"), l.value(QStringLiteral("port")).toInt(0)};
            if (const int f = l.value(QStringLiteral("fromPort")).toInt(0)) row.append(f);
            links.append(row);
        }
        out.insert(QStringLiteral("links"), links);
    }
    for (const char *k : {"keyMixers", "keyLinks"})
        if (g.contains(QLatin1String(k))) out.insert(QLatin1String(k), g.value(QLatin1String(k)));
    return out;
}

// A title clip as {text, ...style keys that differ from the defaults of a
// new title (TitleClips::defaultParamsJson)}.
QJsonObject compactTitle(const QJsonObject &tp)
{
    static const QJsonObject defaults{
        {QStringLiteral("font-desc"), QStringLiteral("Sans Bold 36")},
        {QStringLiteral("color"), double(0xFFFFFFFFu)},
        {QStringLiteral("outline-color"), double(0xFF000000u)},
        {QStringLiteral("foreground-color"), 0.0},
        {QStringLiteral("draw-shadow"), true},
        {QStringLiteral("shaded-background"), false},
        {QStringLiteral("halignment"), QStringLiteral("position")},
        {QStringLiteral("valignment"), QStringLiteral("position")},
        {QStringLiteral("xpos"), 0.5},
        {QStringLiteral("ypos"), 0.5},
        {QStringLiteral("line-alignment"), QStringLiteral("center")},
    };
    QJsonObject o{{QStringLiteral("text"), tp.value(QStringLiteral("text")).toString()}};
    for (auto it = tp.begin(); it != tp.end(); ++it) {
        if (it.key() == QLatin1String("text")) continue;
        if (defaults.contains(it.key()) && defaults.value(it.key()) == it.value()) continue;
        o.insert(it.key(), it.value());
    }
    return o;
}

QString baseName(const QString &path)
{
    const int i = path.lastIndexOf(QLatin1Char('/'));
    return i < 0 ? path : path.mid(i + 1);
}

} // namespace

QJsonObject TimelineQueries::getTimeline(const QJsonObject &args) const
{
    QElapsedTimer timer;
    timer.start();
    QJsonObject g = guard();
    if (!g.isEmpty()) return g;
    const double fps = projectFps();

    // The active timeline (the tools act on it); added to every get_timeline
    // result so callers know which timeline the rows describe.
    QString timelineId, timelineName;
    if (m_edit && m_edit->timelineStore()) {
        QObject *store = m_edit->timelineStore();
        timelineId = store->property("activeId").toString();
        QVariant nm;
        if (QMetaObject::invokeMethod(store, "activeName", Qt::DirectConnection, Q_RETURN_ARG(QVariant, nm)))
            timelineName = qmlString(nm);
    }

    // ---- arguments
    McpTime::TimeArg fromT, toT;
    QJsonObject e = McpTime::resolveTime(args, QStringLiteral("from"), fps, &fromT);
    if (!e.isEmpty()) return e;
    e = McpTime::resolveTime(args, QStringLiteral("to"), fps, &toT);
    if (!e.isEmpty()) return e;
    Range range;
    range.hasFrom = fromT.given;
    range.hasTo = toT.given;
    range.from = fromT.seconds;
    range.to = toT.seconds;
    if (range.hasFrom && range.hasTo && toT.frame <= fromT.frame)
        return invalid(QStringLiteral("The end of the range (to_*) must be after its start (from_*)."));
    Unit unit = Unit::Frames;
    if (args.contains(QStringLiteral("time_format")) && !parseUnit(str(args, "time_format"), &unit))
        return invalid(QStringLiteral("time_format must be frames, seconds or timecode"));
    bool wantFx = true, wantKf = false, wantTitles = true, wantTrans = true, wantMedia = true;
    if (args.contains(QStringLiteral("include"))) {
        wantFx = wantKf = wantTitles = wantTrans = wantMedia = false;
        for (const QJsonValue &v : args.value(QStringLiteral("include")).toArray()) {
            const QString k = v.toString();
            if (k == QLatin1String("effects")) wantFx = true;
            else if (k == QLatin1String("keyframes")) wantKf = true;
            else if (k == QLatin1String("titles")) wantTitles = true;
            else if (k == QLatin1String("transitions")) wantTrans = true;
            else if (k == QLatin1String("media")) wantMedia = true;
        }
        if (wantKf) wantFx = true;
    }
    const bool withEnd = args.value(QStringLiteral("withEnd")).toBool(false);
    const int offset = args.value(QStringLiteral("offset")).toInt(0);
    const int limit = args.value(QStringLiteral("limit")).toInt(20000);
    const qint64 maxBytes = args.contains(QStringLiteral("maxBytes")) ? qint64(args.value(QStringLiteral("maxBytes")).toDouble())
                                                                       : qint64(200000);

    const Model m = model();
    // trackId and trackIds merge (union); unknown ids -> not_found.
    QSet<QString> trackFilter;
    QStringList unknownTracks;
    auto addTrack = [&](const QString &t) {
        if (!m.trackIndex.contains(t)) unknownTracks << t;
        trackFilter.insert(t);
    };
    if (args.contains(QStringLiteral("trackId"))) addTrack(args.value(QStringLiteral("trackId")).toString());
    for (const QJsonValue &v : args.value(QStringLiteral("trackIds")).toArray()) addTrack(v.toString());
    if (!unknownTracks.isEmpty())
        return EditCommands::error(QStringLiteral("not_found"),
                                   QStringLiteral("No track %1").arg(unknownTracks.join(QStringLiteral(", "))),
                                   QJsonObject{{QStringLiteral("trackIds"), QJsonArray::fromStringList(unknownTracks)}});

    // ---- clips per track, in time order
    const int nTracks = int(m.tracks.size());
    QList<QList<int>> perTrack(nTracks);
    QList<int> trackTotal(nTracks, 0);
    double dur = 0;
    bool speeds = false;        // any clip with another speed: a last column for it
    for (int i = 0; i < m.clips.size(); ++i) {
        const QJsonObject c = m.clips[i].toObject();
        speeds = speeds || speedOf(c) != 1.0;
        dur = std::max(dur, m.end(c));
        const int ti = m.trackIndex.value(str(c, "trackId"), -1);
        if (ti < 0) continue;
        ++trackTotal[ti];
        if (!trackFilter.isEmpty() && !trackFilter.contains(str(c, "trackId"))) continue;
        if (!range.overlaps(m.start(c), m.end(c))) continue;
        perTrack[ti].append(i);
    }
    QList<QPair<int, int>> seq;   // (track, clip index in m.clips)
    for (int ti = 0; ti < nTracks; ++ti) {
        QList<int> &rows = perTrack[ti];
        std::sort(rows.begin(), rows.end(), [&](int a, int b) {
            const QJsonObject ca = m.clips[a].toObject(), cb = m.clips[b].toObject();
            if (std::fabs(m.start(ca) - m.start(cb)) > kEps) return m.start(ca) < m.start(cb);
            return str(ca, "clipId") < str(cb, "clipId");
        });
        for (int r : std::as_const(rows)) seq.append({ti, r});
    }
    const int total = int(seq.size());

    // ---- static parts
    auto ps = [](const char *k) { return ProjectSettings::value(QLatin1String(k)); };
    auto dim = [&](const char *k) -> QJsonValue {
        bool ok = false;
        const int v = ps(k).toString().toInt(&ok);
        return ok && v > 0 ? QJsonValue(v) : QJsonValue(QJsonValue::Null);
    };
    QJsonObject columns{
        {QStringLiteral("clips"), withEnd ? QJsonArray{QStringLiteral("id"), QStringLiteral("start"), QStringLiteral("dur"),
                                                       QStringLiteral("end"), QStringLiteral("in"), QStringLiteral("src"),
                                                       QStringLiteral("flags"), QStringLiteral("link"), QStringLiteral("name")}
                                          : QJsonArray{QStringLiteral("id"), QStringLiteral("start"), QStringLiteral("dur"),
                                                       QStringLiteral("in"), QStringLiteral("src"), QStringLiteral("flags"),
                                                       QStringLiteral("link"), QStringLiteral("name")}},
    };
    if (speeds) {
        QJsonArray names = columns.value(QStringLiteral("clips")).toArray();
        names.append(QStringLiteral("speed (none = 1; 2 = twice as fast, dur * speed of media is shown)"));
        columns.insert(QStringLiteral("clips"), names);
    }
    if (wantTrans)
        columns.insert(QStringLiteral("transitions"),
                       QJsonArray{QStringLiteral("from"), QStringLiteral("to"), QStringLiteral("start"),
                                  QStringLiteral("dur"), QStringLiteral("type"), QStringLiteral("cut")});
    if (wantFx)
        columns.insert(QStringLiteral("effects"), QJsonArray{QStringLiteral("id"), QStringLiteral("type"),
                                                             QStringLiteral("enabled"), QStringLiteral("params")});
    if (wantMedia)
        columns.insert(QStringLiteral("media"),
                       QJsonArray{QStringLiteral("id"), QStringLiteral("path"), QStringLiteral("type"),
                                  QStringLiteral("dur"), QStringLiteral("fps"), QStringLiteral("width"),
                                  QStringLiteral("height"), QStringLiteral("missing"), QStringLiteral("hasVideo"),
                                  QStringLiteral("hasAudio")});
    if (wantFx)
        columns.insert(QStringLiteral("grades"), QStringLiteral("clipId -> {on, nodes: [[id, type, enabled, params]], links: [[from, to, port, (fromPort of a splitter)]] (graph only)}: the Colour tab grade, runs AFTER the effects list"));
    columns.insert(QStringLiteral("flags"), QStringLiteral("V video, A audio, T title clip, M media missing"));
    QJsonObject project{
        {QStringLiteral("name"), ps("project/name").toString()},
        {QStringLiteral("width"), dim("project/width")},
        {QStringLiteral("height"), dim("project/height")},
        {QStringLiteral("duration"), timeValue(dur, fps, unit)},
        {QStringLiteral("trackCount"), nTracks},
        {QStringLiteral("clipCount"), int(m.clips.size())},
    };
    QJsonArray tracksMeta;
    for (int i = 0; i < nTracks; ++i) {
        const QJsonObject t = m.tracks[i].toObject();
        QJsonObject o{
            {QStringLiteral("id"), str(t, "trackId")},
            {QStringLiteral("index"), i},
            {QStringLiteral("type"), str(t, "type")},
            {QStringLiteral("name"), str(t, "name")},
            {QStringLiteral("muted"), t.value(QStringLiteral("muted")).toBool()},
            {QStringLiteral("hidden"), t.value(QStringLiteral("hidden")).toBool()},
            {QStringLiteral("locked"), t.value(QStringLiteral("locked")).toBool()},
            {QStringLiteral("solo"), t.value(QStringLiteral("solo")).toBool()},
            {QStringLiteral("volume"), t.value(QStringLiteral("volume")).toDouble(1.0)},
            {QStringLiteral("clipCount"), trackTotal[i]},
        };
        if (t.value(QStringLiteral("pan")).toDouble(0.0) != 0.0) o.insert(QStringLiteral("pan"), t.value(QStringLiteral("pan")).toDouble());
        if (t.value(QStringLiteral("disabled")).toBool()) o.insert(QStringLiteral("disabled"), true);
        tracksMeta.append(o);
    }

    // Everything but the rows, plus slack for the keys that appear later
    // (`clips` per track, `note`, ...), is reserved up front.
    QJsonObject skeleton{
        {QStringLiteral("ok"), true}, {QStringLiteral("revision"), double(m.revision)},
        {QStringLiteral("timeUnit"), unitName(unit)}, {QStringLiteral("fps"), fps}, {QStringLiteral("fpsText"), McpTime::fpsText(fps)},
        {QStringLiteral("project"), project}, {QStringLiteral("columns"), columns}, {QStringLiteral("tracks"), tracksMeta},
        {QStringLiteral("total"), total}, {QStringLiteral("offset"), offset}, {QStringLiteral("returned"), total},
        {QStringLiteral("nextOffset"), total}, {QStringLiteral("truncated"), false}, {QStringLiteral("hasMore"), false},
    };
    const qint64 reserve = jsonSize(skeleton) + 14 * nTracks + 600;
    SizeBudget budget(maxBytes, reserve);

    // ---- rows
    BackendManager *b = backend();
    ProjectBinModel *bin = b ? b->projectBinModel() : nullptr;
    QHash<QString, int> mediaSeen;       // media id -> row
    QJsonArray mediaRows;
    QHash<QString, QString> pathIds;     // clips without a bin item: path -> synthetic id
    const QHash<QString, QStringList> noUsed;
    QList<QJsonArray> trackRows(nTracks);
    QJsonObject effects, titles, grades;
    QJsonArray transitions;

    int returned = 0;
    bool capped = false;
    int idx = offset;
    for (; idx < total && returned < limit; ++idx) {
        const int ti = seq[idx].first;
        const QJsonObject c = m.clips[seq[idx].second].toObject();
        const QString id = str(c, "clipId");
        const bool title = str(c, "clipKind") == QLatin1String("title");
        const double s = m.start(c), d = num(c, "durationSeconds");
        const qint64 sf = TimeFmt::frameOf(s, fps), ef = TimeFmt::frameOf(s + d, fps);

        // media reference
        QString src;
        bool synthetic = false;     // no bin item: "p<n>" per distinct path
        QJsonArray newMedia;
        const QString path = title ? QString() : localPath(str(c, "itemPath"));
        const QString inner = str(c, "timelineRef");      // another timeline as a clip
        bool missing = false;
        if (!inner.isEmpty()) {
            missing = !m.timelineNames.contains(inner);
            src = QStringLiteral("timeline:") + inner;
            if (wantMedia && !mediaSeen.contains(src))
                newMedia = QJsonArray{src, QJsonValue(QJsonValue::Null), QStringLiteral("timeline"),
                                      timeValue(num(c, "nestedLength"), fps, unit), fps, QJsonValue(QJsonValue::Null),
                                      QJsonValue(QJsonValue::Null), missing, c.value(QStringLiteral("hasVideo")).toBool(),
                                      c.value(QStringLiteral("hasAudio")).toBool() || c.value(QStringLiteral("isLinked")).toBool()};
        } else if (!title) {
            const QString itemId = str(c, "sourceItemId");
            missing = m.missingClips.contains(id) || (!itemId.isEmpty() && m.missingItems.contains(itemId));
            src = itemId;
            if (src.isEmpty() && bin && !str(c, "itemPath").isEmpty()) src = bin->itemIdForPath(str(c, "itemPath"));
            if (src.isEmpty() && !path.isEmpty()) {
                const auto it = pathIds.constFind(path);
                synthetic = true;
                src = it != pathIds.constEnd() ? *it : QStringLiteral("p%1").arg(pathIds.size() + 1);
                if (!wantMedia) { src.clear(); synthetic = false; }
            }
            if (!src.isEmpty() && !mediaSeen.contains(src) && wantMedia) {
                QJsonObject it;
                const QModelIndex ix = bin ? bin->indexFromItemId(src) : QModelIndex();
                if (ix.isValid()) it = binItemJson(bin, ix, QJsonValue(), noUsed);
                const QJsonValue mdur = it.value(QStringLiteral("duration_s"));
                newMedia = QJsonArray{
                    src, it.isEmpty() ? strOrNull(path) : it.value(QStringLiteral("path")),
                    it.isEmpty() ? QJsonValue(QJsonValue::Null) : it.value(QStringLiteral("mediaType")),
                    mdur.isDouble() ? timeValue(mdur.toDouble(), fps, unit) : QJsonValue(QJsonValue::Null),
                    it.value(QStringLiteral("fps")), it.value(QStringLiteral("width")), it.value(QStringLiteral("height")),
                    it.isEmpty() ? missing : it.value(QStringLiteral("missing")).toBool(),
                    it.isEmpty() ? c.value(QStringLiteral("hasVideo")).toBool() : it.value(QStringLiteral("hasVideo")).toBool(),
                    it.isEmpty() ? c.value(QStringLiteral("hasAudio")).toBool() : it.value(QStringLiteral("hasAudio")).toBool()};
            }
        }
        QString name = m.timelineNames.value(inner, str(c, "itemName"));
        QString titleText;
        QJsonObject titleOut;
        if (title) {
            const QJsonObject tp = parseObjectOrNull(str(c, "titleParams")).toObject();
            titleText = tp.value(QStringLiteral("text")).toString();
            titleOut = compactTitle(tp);
            if (name == titleText) name.clear();
        } else if (!path.isEmpty() && baseName(path) == name) {
            name.clear();
        }
        const bool linked = c.value(QStringLiteral("isLinked")).toBool() && !str(c, "linkedClipId").isEmpty();
        QJsonArray cells{id, timeValue(s, fps, unit), durationValue(sf, ef, d, fps, unit)};
        if (withEnd) cells.append(timeValue(s + d, fps, unit));
        for (const QJsonValue &v : QJsonArray{timeValue(num(c, "sourceOffset"), fps, unit),
            src.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(src),
            flagString(c.value(QStringLiteral("hasVideo")).toBool(), c.value(QStringLiteral("hasAudio")).toBool(), title, missing),
            linked ? QJsonValue(str(c, "linkedClipId")) : QJsonValue(QJsonValue::Null), name})
            cells.append(v);
        if (speedOf(c) != 1.0) cells.append(speedOf(c));
        QJsonArray row = trimRow(cells);
        qint64 cost = jsonSize(row) + 1;

        QJsonArray fx;
        if (wantFx) {
            fx = compactEffects(c, fps, unit, wantKf);
            if (!fx.isEmpty()) cost += jsonSize(id) + 2 + jsonSize(fx);
        }
        QJsonObject gr;
        if (wantFx) {
            gr = compactGrade(c, fps, unit, wantKf);
            if (!gr.isEmpty()) cost += jsonSize(id) + 2 + jsonSize(gr);
        }
        if (wantTitles && title) cost += jsonSize(id) + 2 + jsonSize(titleOut);
        QJsonArray trow;
        if (wantTrans) {
            const auto it = m.transOut.constFind(id);
            if (it != m.transOut.constEnd()) {
                const QJsonObject &t = *it;
                const double ts = num(t, "start_s");
                trow = QJsonArray{id, t.value(QStringLiteral("toClipId")), timeValue(ts, fps, unit),
                                  durationValue(TimeFmt::frameOf(ts, fps), TimeFmt::frameOf(num(t, "end_s"), fps),
                                                num(t, "duration_s"), fps, unit),
                                  str(t, "type"), timeValue(num(t, "cut_s"), fps, unit)};
                cost += jsonSize(trow) + 1;
            }
        }
        if (!newMedia.isEmpty()) cost += jsonSize(newMedia) + 1;
        if (!budget.tryAdd(cost)) { capped = true; break; }

        if (!newMedia.isEmpty()) {
            mediaSeen.insert(src, int(mediaRows.size()));
            mediaRows.append(newMedia);
        }
        if (synthetic && !pathIds.contains(path)) pathIds.insert(path, src);
        trackRows[ti].append(row);
        if (!fx.isEmpty()) effects.insert(id, fx);
        if (!gr.isEmpty()) grades.insert(id, gr);
        if (wantTitles && title) titles.insert(id, titleOut);
        if (!trow.isEmpty()) transitions.append(trow);
        ++returned;
    }
    const int next = offset + returned;
    const bool more = next < total;

    QJsonArray tracksOut;
    for (int i = 0; i < nTracks; ++i) {
        QJsonObject t = tracksMeta[i].toObject();
        if (!trackRows[i].isEmpty()) t.insert(QStringLiteral("clips"), trackRows[i]);
        tracksOut.append(t);
    }
    QJsonObject out{
        {QStringLiteral("ok"), true},
        {QStringLiteral("revision"), double(m.revision)},
        {QStringLiteral("timelineId"), timelineId},
        {QStringLiteral("timelineName"), timelineName},
        {QStringLiteral("timeUnit"), unitName(unit)},
        {QStringLiteral("fps"), fps},
        {QStringLiteral("fpsText"), McpTime::fpsText(fps)},
        {QStringLiteral("project"), project},
        {QStringLiteral("columns"), columns},
        {QStringLiteral("tracks"), tracksOut},
        {QStringLiteral("total"), total},
        {QStringLiteral("offset"), offset},
        {QStringLiteral("returned"), returned},
        {QStringLiteral("nextOffset"), more ? QJsonValue(next) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("truncated"), capped},
        {QStringLiteral("hasMore"), more},
    };
    if (wantTrans) out.insert(QStringLiteral("transitions"), transitions);
    if (wantFx) { out.insert(QStringLiteral("effects"), effects); out.insert(QStringLiteral("grades"), grades); }
    if (wantFx && !m.grade.isEmpty())           // that of the whole timeline, its time is the timeline's
        out.insert(QStringLiteral("timelineGrade"),
                   compactGrade(QJsonObject{{QStringLiteral("effects"), QString::fromUtf8(QJsonDocument(m.grade).toJson(QJsonDocument::Compact))}},
                                m.fps, unit, wantKf));
    if (wantTitles) out.insert(QStringLiteral("titles"), titles);
    if (wantMedia) out.insert(QStringLiteral("media"), mediaRows);
    if (more)
        out.insert(QStringLiteral("note"),
                   capped ? QStringLiteral("Output limited to %1 bytes: returned clips %2..%3 of %4. Call again with offset=%3 "
                                           "(or narrow with trackId / from_* / to_*, or drop include parts) to get the rest.")
                                .arg(maxBytes).arg(offset).arg(next).arg(total)
                          : QStringLiteral("Returned clips %1..%2 of %3 (limit %4). Call again with offset=%2 for the rest.")
                                .arg(offset).arg(next).arg(total).arg(limit));
    qInfo().noquote() << QStringLiteral("get_timeline: %1 of %2 clips, ~%3 bytes, %4 ms")
                             .arg(returned).arg(total).arg(budget.used()).arg(timer.elapsed());
    return out;
}

QJsonObject TimelineQueries::listEffectTypes(const QJsonObject &args) const
{
    const QString media = args.value(QStringLiteral("mediaType")).toString();
    QJsonArray out;
    const QJsonArray cats = m_edit ? m_edit->effectCatalog() : QJsonArray();
    for (const QJsonValue &cv : cats) {
        const QJsonObject cat = cv.toObject();
        for (const QJsonValue &iv : cat.value(QStringLiteral("items")).toArray()) {
            const QJsonObject it = iv.toObject();
            if (str(it, "type").isEmpty()) continue;
            if (!media.isEmpty() && str(it, "mediaType") != media) continue;
            out.append(QJsonObject{
                {QStringLiteral("type"), str(it, "type")},
                {QStringLiteral("name"), str(it, "name")},
                {QStringLiteral("category"), str(cat, "name")},
                {QStringLiteral("group"), strOrNull(str(it, "group"))},
                {QStringLiteral("mediaType"), str(it, "mediaType")},
                {QStringLiteral("params"), it.value(QStringLiteral("params")).toObject()},
                {QStringLiteral("paramInfo"), EffectParamInfo::paramInfoJson(str(it, "type"))},
            });
        }
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("effectTypes"), out}};
}
