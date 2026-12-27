#include "MediaTools.h"
#include "BinItemJson.h"
#include "../edit/UndoStack.h"
#include "TimeArgs.h"
#include "TimeFmt.h"
#include "ToolRegistry.h"
#include "core/BackendManager.h"
#include "core/ProjectBinModel.h"
#include "core/edit/EditCommands.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QPersistentModelIndex>
#include <QQmlEngine>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

using namespace McpTime;

namespace {

const int kListCap = 200;          // default `limit`: items listed in an import result (the total is always given)
const int kAutoListMax = 25;       // an import of more items than this lists none unless listItems:true
const int kMaxProblems = 200;      // problems listed in an error
const int kScanDepth = 16;         // ProjectBinModel's own import depth cap
const double kDefaultStillSeconds = 5.0;

QString S(const char *s) { return QString::fromLatin1(s); }

QJsonObject err(const QString &code, const QString &message, const QJsonObject &details = {})
{
    return EditCommands::error(code, message, details);
}

EditContext editContext(const CallContext &c)
{
    EditContext e;
    e.source = c.source;
    e.clientName = c.clientName;
    return e;
}

QString localPathOf(const QString &p)
{
    if (p.startsWith(QLatin1String("file:"))) return QUrl(p).toLocalFile();
    return p;
}

QJsonValue strOrNull(const QString &s)
{
    return s.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(s);
}

void echoTime(QJsonObject *o, const QString &base, qint64 frame, double fps)
{
    o->insert(base + S("_s"), TimeFmt::round6(TimeFmt::secondsOfFrame(frame, fps)));
    o->insert(base + S("_tc"), TimeFmt::timecodeOfFrame(frame, fps));
    o->insert(base + S("_frame"), double(frame));
}

// The bin item as the tools need it.
struct BinInfo {
    QString id, name, path, type;   // type: video | audio | image | title | file
    bool folder = false, pseudo = false, missing = false, hasVideo = false, hasAudio = false;
    double durationS = -1;          // -1 unknown
    QString titleParams;
};

bool binInfo(ProjectBinModel *bin, const QString &id, BinInfo *out)
{
    const QModelIndex ix = bin->indexFromItemId(id);
    if (!ix.isValid() || bin->data(ix, ProjectBinModel::SyntheticRole).toBool()) return false;
    auto role = [&](int r) { return bin->data(ix, r); };
    out->id = id;
    out->name = role(ProjectBinModel::NameRole).toString();
    out->path = role(ProjectBinModel::PathRole).toString();
    out->type = role(ProjectBinModel::TypeRole).toString();
    out->folder = role(ProjectBinModel::IsFolderRole).toBool();
    out->pseudo = role(ProjectBinModel::PseudoRole).toBool();
    out->missing = role(ProjectBinModel::MissingRole).toBool();
    out->hasVideo = role(ProjectBinModel::VideoRole).toBool();
    out->hasAudio = role(ProjectBinModel::AudioRole).toBool();
    out->durationS = TimeFmt::parseDuration(role(ProjectBinModel::DurationRole).toString());
    out->titleParams = role(ProjectBinModel::TitleParamsRole).toString();
    return true;
}

// local path -> bin item id of every file-backed item.
QHash<QString, QString> binPathIndex(ProjectBinModel *bin)
{
    QHash<QString, QString> out;
    std::function<void(const QModelIndex &)> walk = [&](const QModelIndex &parent) {
        for (int r = 0; r < bin->rowCount(parent); ++r) {
            const QModelIndex ix = bin->index(r, 0, parent);
            if (bin->data(ix, ProjectBinModel::SyntheticRole).toBool()) continue;   // a timeline's clip, no bin item
            if (bin->data(ix, ProjectBinModel::IsFolderRole).toBool()) {
                walk(ix);
                continue;
            }
            const QString p = bin->data(ix, ProjectBinModel::PathRole).toString();
            if (!p.isEmpty())
                out.insert(QDir::cleanPath(localPathOf(p)), bin->data(ix, ProjectBinModel::IdRole).toString());
        }
    };
    walk(QModelIndex());
    return out;
}

// Supported media files under `dir`, the way ProjectBinModel::importFolderTreeInto
// finds them (same filters, depth cap; hidden files / symlinks excluded).
void scanMedia(ProjectBinModel *bin, const QDir &dir, bool recursive, int depth, QStringList *out)
{
    if (depth > kScanDepth) return;
    const QFileInfoList files = dir.entryInfoList(QDir::Files | QDir::NoSymLinks | QDir::Readable, QDir::Name);
    for (const QFileInfo &fi : files)
        if (bin->isSupportedMediaFile(fi.fileName())) out->append(QDir::cleanPath(fi.absoluteFilePath()));
    if (!recursive) return;
    const QFileInfoList subs =
        dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::Readable, QDir::Name);
    for (const QFileInfo &sub : subs) scanMedia(bin, QDir(sub.absoluteFilePath()), true, depth + 1, out);
}

QJsonObject problem(const QString &path, const QString &what, const QString &message,
                    const QString &itemId = QString(), const QString &inFolder = QString())
{
    QJsonObject o{{S("path"), path}, {S("problem"), what}, {S("message"), message}};
    if (!itemId.isEmpty()) o.insert(S("itemId"), itemId);
    if (!inFolder.isEmpty()) o.insert(S("inFolder"), inFolder);
    return o;
}

// The shared bin item shape (BinItemJson.h) + metadataReady.
QJsonObject binItemJson(ProjectBinModel *bin, const QModelIndex &ix, bool metadataReady)
{
    QJsonObject o = McpBin::itemJson(bin, ix, McpBin::parentIdOf(bin, ix));
    if (o.value(S("kind")).toString() != QLatin1String("folder")) o.insert(S("metadataReady"), metadataReady);
    return o;
}

// Pre-order walk of a bin folder's subtree (the folder itself first).
void collectSubtree(ProjectBinModel *bin, const QModelIndex &ix, QList<QPersistentModelIndex> *out)
{
    out->append(QPersistentModelIndex(ix));
    if (!bin->data(ix, ProjectBinModel::IsFolderRole).toBool()) return;
    for (int r = 0; r < bin->rowCount(ix); ++r) collectSubtree(bin, bin->index(r, 0, ix), out);
}

// A folder argument ("" = the top level of Files): the error, empty when it is good.
QJsonObject folderError(const ProjectBinModel *b, const QString &arg, const QString &id)
{
    if (id.isEmpty()) return {};
    const QModelIndex ix = b->indexFromItemId(id);
    if (!ix.isValid() || b->data(ix, ProjectBinModel::SyntheticRole).toBool())
        return err(S("not_found"), S("No bin folder %1 (list_bin_items shows the ids).").arg(id));
    if (!b->data(ix, ProjectBinModel::IsFolderRole).toBool()) return invalidArg(S("%1 %2 is not a folder.").arg(arg, id));
    if (b->sectionOf(id) != QLatin1String("files"))
        return invalidArg(S("%1 %2 is inside the Virtual group, which takes no files; use a folder under Filesystem (or omit %1).").arg(arg, id));
    return {};
}

} // namespace

// ---------------------------------------------------------------- setup

MediaTools::MediaTools(EditCommands *edit, QQmlEngine *engine, QObject *root, QObject *parent)
    : QObject(parent), m_edit(edit), m_engine(engine), m_root(root)
{
}

BackendManager *MediaTools::backend() const
{
    if (!m_engine) return nullptr;
    // Qt 6.4: the (uri, name) overload of singletonInstance is 6.5+.
    const int id = qmlTypeId("VideoEditor", 1, 0, "Backend");
    if (id < 0) return nullptr;
    return m_engine->singletonInstance<BackendManager *>(id);
}

ProjectBinModel *MediaTools::bin() const
{
    BackendManager *b = backend();
    return b ? b->projectBinModel() : nullptr;
}

void MediaTools::registerTools(ToolRegistry *registry)
{
    const QJsonObject clipSpec = ToolRegistry::loadSpec(S("add_clip"));
    if (!clipSpec.isEmpty())
        registry->registerTool(clipSpec, ToolRegistry::Mode::Exclusive,
                               [this](const QJsonObject &a, const CallContext &c) { return addClip(a, c); });
    const QJsonObject clipsSpec = ToolRegistry::loadSpec(S("add_clips"));
    if (!clipsSpec.isEmpty())
        registry->registerTool(clipsSpec, ToolRegistry::Mode::Exclusive,
                               [this](const QJsonObject &a, const CallContext &c) { return addClips(a, c); });
    const QJsonObject importSpec = ToolRegistry::loadSpec(S("import_media"));
    if (!importSpec.isEmpty())
        // waitForMetadata_s is at most 60 s; the registry's own timeout stays above it.
        registry->registerAsyncTool(importSpec, ToolRegistry::Mode::Exclusive,
                                    [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
                                        importMedia(a, c, std::move(done));
                                    },
                                    90000);
    const QJsonObject folderSpec = ToolRegistry::loadSpec(S("create_bin_folder"));
    if (!folderSpec.isEmpty())
        registry->registerTool(folderSpec, ToolRegistry::Mode::Exclusive,
                               [this](const QJsonObject &a, const CallContext &c) { return createBinFolder(a, c); });
    const QJsonObject moveSpec = ToolRegistry::loadSpec(S("move_bin_items"));
    if (!moveSpec.isEmpty())
        registry->registerTool(moveSpec, ToolRegistry::Mode::Exclusive,
                               [this](const QJsonObject &a, const CallContext &c) { return moveBinItems(a, c); });
    const QJsonObject removeSpec = ToolRegistry::loadSpec(S("remove_bin_items"));
    if (!removeSpec.isEmpty())
        registry->registerTool(removeSpec, ToolRegistry::Mode::Exclusive,
                               [this](const QJsonObject &a, const CallContext &c) { return removeBinItems(a, c); });
}

// ---------------------------------------------------------------- add_clip / add_clips

namespace {

// One resolved add_clip item (single call or an entry of add_clips).
struct ItemPlan {
    EditCommands::AddClipSpec spec;
    TimeArg st, in, du;
    qint64 durFrames = 0;
    QJsonArray warnings;
};

// Validates one item's arguments against the bin and resolves the times to
// frames. `chainEnd` (add_clips only) maps a track id to the end frame of the
// previous item of the batch on it (after_previous); null for add_clip.
// Overlaps / tracks / locks are EditCommands' part.
QJsonObject planItem(const EditCommands *edit, ProjectBinModel *b, const QJsonObject &a, double fps, const QString &defaultTrack,
                     const QHash<QString, qint64> *chainEnd, ItemPlan *out)
{
    TimeArg gap;
    QJsonObject e = resolveTime(a, S("start"), fps, &out->st);
    if (!e.isEmpty()) return e;
    e = resolveTime(a, S("gap"), fps, &gap);
    if (!e.isEmpty()) return e;
    e = resolveTime(a, S("inPoint"), fps, &out->in);
    if (!e.isEmpty()) return e;
    e = resolveTime(a, S("duration"), fps, &out->du);
    if (!e.isEmpty()) return e;
    const TimeArg &st = out->st, &in = out->in, &du = out->du;
    if (du.given && du.frame < 1) return invalidArg(S("The duration must be at least one frame."));

    const QString trackId = a.contains(S("trackId")) ? a.value(S("trackId")).toString() : defaultTrack;
    if (trackId.isEmpty())
        return invalidArg(S("trackId is required (on the item, or as the top-level default of add_clips)."));

    const bool afterPrev = a.value(S("after_previous")).toBool(false);
    if (afterPrev) {
        if (st.given)
            return invalidArg(S("after_previous and start_s / start_tc / start_frame are alternatives; give one."));
        const auto it = chainEnd ? chainEnd->constFind(trackId) : QHash<QString, qint64>::const_iterator();
        if (!chainEnd || it == chainEnd->constEnd())
            return invalidArg(S("after_previous needs an earlier item of this call on the same track (%1); the first "
                                "item of a track needs an explicit start.").arg(trackId));
        out->st.given = true;
        out->st.frame = *it + (gap.given ? gap.frame : 0);
        out->st.seconds = TimeFmt::secondsOfFrame(out->st.frame, fps);
        out->st.requestedSeconds = out->st.seconds;
        out->st.form = S("frame");
        out->st.snapped = false;
    } else {
        if (gap.given) return invalidArg(S("gap_* only goes with after_previous:true."));
        if (!st.given)
            return invalidArg(chainEnd ? S("The start time is required: exactly one of start_s, start_tc, start_frame "
                                           "- or after_previous:true after an earlier item on the same track.")
                                       : S("The start time is required: exactly one of start_s, start_tc or start_frame."));
    }

    const QString timelineId = a.value(S("timelineId")).toString();
    if (a.contains(S("timelineId")) == a.contains(S("binItemId")))
        return invalidArg(S("Give exactly one of binItemId and timelineId."));
    const QString itemId = timelineId.isEmpty() ? a.value(S("binItemId")).toString() : timelineId;
    BinInfo item;
    if (!timelineId.isEmpty()) {
        const QJsonObject r = edit->nestedPlacement(timelineId);
        if (!r.value(S("ok")).toBool()) return r;
        const QJsonObject c = r.value(S("clip")).toObject();
        item.name = c.value(S("itemName")).toString();
        item.type = S("timeline");
        item.hasVideo = c.value(S("hasVideo")).toBool();
        item.hasAudio = c.value(S("hasAudio")).toBool();
        item.durationS = c.value(S("durationSeconds")).toDouble();
    } else if (!binInfo(b, itemId, &item) || item.pseudo)
        return err(S("not_found"), S("No bin item %1 (list_bin_items shows the ids).").arg(itemId));
    if (item.folder)
        return invalidArg(S("Bin item %1 is a folder; give a file or title item.").arg(itemId));
    const bool isTitle = item.type == QLatin1String("title");
    const bool isStill = item.type == QLatin1String("image");
    const bool isMedia = item.type == QLatin1String("video") || item.type == QLatin1String("audio")
                         || !timelineId.isEmpty();
    if (!isTitle && !isStill && !isMedia)
        return invalidArg(S("Bin item %1 is not video, audio, image or a title (type %2).").arg(itemId, item.type));
    if (item.missing)
        return err(S("invalid_argument"), S("The file of bin item %1 is missing on disk (relink it first).").arg(itemId),
                   QJsonObject{{S("itemId"), itemId}, {S("missing"), true}});
    if ((isTitle || isStill) && in.frame != 0)
        return invalidArg(S("inPoint applies to video and audio files only; %1 has no source timeline.")
                              .arg(isTitle ? S("a title") : S("an image")));

    // Length: given, else the media's remaining length after inPoint (video /
    // audio), else 5 s (image, title). A given length beyond the media's
    // remaining length (1.5 frames of slack) is refused: invalid_argument with
    // details.reason out_of_range and the longest length that fits.
    qint64 durFrames = du.frame;
    if (item.type == QLatin1String("video") && !a.contains(S("audio")) && b->itemStillRead(itemId))
        return err(S("busy"), S("%1 is still being read, so it is not known whether it has sound; retry shortly.").arg(itemId),
                   QJsonObject{{S("reason"), S("metadata_pending")}, {S("retryAfterMs"), 500}});
    if (isMedia) {
        if (item.durationS < 0) {
            if (!du.given)
                return err(S("busy"),
                           S("The media length of %1 is not known yet (metadata still being read); retry shortly or "
                             "give duration_s.").arg(itemId),
                           QJsonObject{{S("reason"), S("metadata_pending")}, {S("retryAfterMs"), 500}});
            out->warnings.append(S("The media length is not known yet; the duration was not checked against it."));
        } else {
            const double avail = item.durationS - in.seconds;
            // (a timeline's length is whole frames, kept as a rounded number)
            const qint64 maxFrames = std::max<qint64>(0, qint64(std::floor(avail * fps + (timelineId.isEmpty() ? 1e-6 : 1e-2))));
            if (!du.given) {
                durFrames = maxFrames;
                if (durFrames < 1)
                    return invalidArg(S("inPoint (%1 s) is at or beyond the end of the media (%2 s).")
                                          .arg(in.seconds).arg(item.durationS));
            } else if (du.seconds > avail + 1.5 / fps) {
                QJsonObject d{{S("reason"), S("out_of_range")},
                              {S("mediaDuration_s"), TimeFmt::round6(item.durationS)},
                              {S("inPoint_s"), TimeFmt::round6(in.seconds)}};
                echoTime(&d, S("maxDuration"), maxFrames, fps);
                return err(S("invalid_argument"),
                           S("out_of_range: inPoint %1 s + duration %2 s is longer than the media (%3 s); the longest "
                             "duration from this inPoint is %4 s (%5 frames).")
                               .arg(in.seconds).arg(du.seconds).arg(item.durationS)
                               .arg(TimeFmt::round6(TimeFmt::secondsOfFrame(maxFrames, fps))).arg(maxFrames),
                           d);
            }
        }
    } else if (!du.given) {
        durFrames = std::max<qint64>(1, TimeFmt::frameOf(kDefaultStillSeconds, fps));
    }
    out->durFrames = durFrames;

    EditCommands::AddClipSpec &spec = out->spec;
    if (timelineId.isEmpty()) spec.binItemId = itemId;
    spec.timelineRef = timelineId;
    if (!timelineId.isEmpty()) spec.nestedLength = item.durationS;
    spec.itemName = item.name;
    spec.itemPath = item.path;
    spec.isTitle = isTitle;
    spec.titleParams = item.titleParams;
    spec.hasVideo = item.hasVideo;
    spec.hasAudio = item.hasAudio;
    // video / audio flags: default = what the media has; an explicit true for
    // a stream it does not have is an error; both off places nothing.
    const bool mediaV = isTitle ? true : item.hasVideo, mediaA = isTitle ? false : item.hasAudio;
    if (a.contains(S("video")) && a.value(S("video")).toBool() && !mediaV)
        return invalidArg(S("video:true, but %1 has no video.").arg(itemId));
    if (a.contains(S("audio")) && a.value(S("audio")).toBool() && !mediaA)
        return invalidArg(S("audio:true, but %1 has no audio.").arg(itemId));
    spec.placeVideo = a.contains(S("video")) ? a.value(S("video")).toBool() : mediaV;
    spec.placeAudio = a.contains(S("audio")) ? a.value(S("audio")).toBool() : mediaA;
    if (!spec.placeVideo && !spec.placeAudio)
        return invalidArg(S("Nothing to place for %1: video and audio are both off (or the media has neither).")
                              .arg(itemId));
    spec.trackId = trackId;
    spec.audioTrackId = a.value(S("audioTrackId")).toString();
    spec.startFrame = out->st.frame;
    spec.durationFrames = durFrames;
    spec.inPointFrame = in.frame;
    spec.fps = fps;
    spec.effectsGiven = a.contains(S("effects"));
    spec.effects = a.value(S("effects")).toArray();
    spec.copyEffectsFromClipId = a.value(S("copyEffectsFromClipId")).toString();
    return {};
}

// start / duration / end / inPoint in s / tc / frame, fps, snappedFrom and the
// item's own warnings onto a result (or one entry of add_clips' items).
void decorate(QJsonObject *r, const ItemPlan &p, double fps)
{
    echoTime(r, S("start"), p.st.frame, fps);
    echoTime(r, S("duration"), p.durFrames, fps);
    echoTime(r, S("end"), p.st.frame + p.durFrames, fps);
    echoTime(r, S("inPoint"), p.in.frame, fps);
    QJsonObject snapped;
    if (p.st.snapped) snapped.insert(S("start_s"), TimeFmt::round6(p.st.requestedSeconds));
    if (p.du.snapped) snapped.insert(S("duration_s"), TimeFmt::round6(p.du.requestedSeconds));
    if (p.in.snapped) snapped.insert(S("inPoint_s"), TimeFmt::round6(p.in.requestedSeconds));
    if (!snapped.isEmpty()) r->insert(S("snappedFrom"), snapped);
    QJsonArray w = r->value(S("warnings")).toArray();
    for (const QJsonValue &x : p.warnings) w.append(x);
    r->insert(S("warnings"), w);
}

QJsonObject itemError(QJsonObject error, int index)
{
    QJsonObject e = error.value(S("error")).toObject();
    QJsonObject d = e.value(S("details")).toObject();
    if (!d.contains(S("itemIndex"))) {
        d.insert(S("itemIndex"), index);
        e.insert(S("details"), d);
        e.insert(S("message"), S("clips[%1]: ").arg(index) + e.value(S("message")).toString());
        error.insert(S("error"), e);
    }
    return error;
}

} // namespace

QJsonObject MediaTools::addClip(const QJsonObject &a, const CallContext &c)
{
    if (!m_edit) return err(S("no_project"), S("Tools are not available."));
    QJsonObject g = m_edit->readyError();
    if (!g.isEmpty()) return g;
    ProjectBinModel *b = bin();
    if (!b) return err(S("engine_error"), S("Project bin not available."));

    const double fps = ToolRegistry::projectFps();
    ItemPlan plan;
    QJsonObject e = planItem(m_edit, b, a, fps, QString(), nullptr, &plan);
    if (!e.isEmpty()) return e;

    QJsonObject r = m_edit->addClip(plan.spec, editContext(c));
    if (!r.value(S("ok")).toBool()) return r;
    r.insert(S("fps"), fps);
    r.insert(S("fpsText"), fpsText(fps));
    decorate(&r, plan, fps);
    return r;
}

QJsonObject MediaTools::addClips(const QJsonObject &a, const CallContext &c)
{
    if (!m_edit) return err(S("no_project"), S("Tools are not available."));
    QJsonObject g = m_edit->readyError();
    if (!g.isEmpty()) return g;
    ProjectBinModel *b = bin();
    if (!b) return err(S("engine_error"), S("Project bin not available."));

    const double fps = ToolRegistry::projectFps();
    const QString defaultTrack = a.value(S("trackId")).toString();
    const QJsonArray clips = a.value(S("clips")).toArray();
    if (clips.isEmpty()) return invalidArg(S("clips is empty."));

    // Resolve every item first (the chain of after_previous runs in order).
    QList<ItemPlan> plans;
    QList<EditCommands::AddClipSpec> specs;
    QHash<QString, qint64> chainEnd;
    for (int i = 0; i < clips.size(); ++i) {
        ItemPlan p;
        const QJsonObject e = planItem(m_edit, b, clips.at(i).toObject(), fps, defaultTrack, &chainEnd, &p);
        if (!e.isEmpty()) return itemError(e, i);
        chainEnd.insert(p.spec.trackId, p.st.frame + p.durFrames);
        specs.append(p.spec);
        plans.append(p);
    }

    QJsonObject r = m_edit->addClips(specs, editContext(c));
    if (!r.value(S("ok")).toBool()) return r;
    QJsonArray items = r.value(S("items")).toArray();
    for (int i = 0; i < items.size() && i < plans.size(); ++i) {
        QJsonObject it = items.at(i).toObject();
        decorate(&it, plans.at(i), fps);
        it.insert(S("index"), i);
        items.replace(i, it);
    }
    r.insert(S("items"), items);
    r.insert(S("fps"), fps);
    r.insert(S("fpsText"), fpsText(fps));
    return r;
}

// ---------------------------------------------------------------- import_media

namespace {

struct ImportRun {
    QPointer<ProjectBinModel> bin;
    QSet<QString> pending;                    // file items whose metadata has not arrived
    QList<QPersistentModelIndex> items;       // everything created, pre-order
    QJsonArray roots;
    QJsonArray warnings;
    QString folderId;
    qint64 revision = 0;
    bool listGiven = false, listItems = false;   // the listItems argument
    int limit = kListCap;                        // the limit argument
    bool finished = false;
    std::function<void(const QJsonObject &)> done;
    QPointer<QObject> ctx;
};

QJsonObject importResult(const ImportRun &r)
{
    int fileCount = 0, folderCount = 0;
    for (const QPersistentModelIndex &pi : r.items) {
        if (!pi.isValid()) continue;
        const bool folder = r.bin->data(QModelIndex(pi), ProjectBinModel::IsFolderRole).toBool();
        (folder ? folderCount : fileCount)++;
    }
    const int total = fileCount + folderCount;
    // Listing rule: listItems (if given) decides; else the items are listed
    // when the import created at most kAutoListMax of them. Otherwise only
    // counts, `roots` and `folders` come back (the AI reads list_bin_items
    // for details). `limit` caps what is listed either way.
    const bool list = r.listGiven ? r.listItems : total <= kAutoListMax;
    QJsonArray items, folders;
    if (list) {
        for (const QPersistentModelIndex &pi : r.items) {
            if (!pi.isValid()) continue;
            if (items.size() >= r.limit) break;
            const QModelIndex ix(pi);
            items.append(binItemJson(r.bin, ix, !r.pending.contains(r.bin->data(ix, ProjectBinModel::IdRole).toString())));
        }
    } else {
        // Folder summary: id, name, parent, number of files created directly in it.
        for (const QPersistentModelIndex &pi : r.items) {
            if (!pi.isValid()) continue;
            const QModelIndex ix(pi);
            if (!r.bin->data(ix, ProjectBinModel::IsFolderRole).toBool()) continue;
            if (folders.size() >= r.limit) break;
            int direct = 0;
            for (int i = 0; i < r.bin->rowCount(ix); ++i)
                if (!r.bin->data(r.bin->index(i, 0, ix), ProjectBinModel::IsFolderRole).toBool()) ++direct;
            folders.append(QJsonObject{{S("itemId"), r.bin->data(ix, ProjectBinModel::IdRole).toString()},
                                       {S("name"), r.bin->data(ix, ProjectBinModel::NameRole).toString()},
                                       {S("parentId"), McpBin::parentIdOf(r.bin, ix)},
                                       {S("files"), direct}});
        }
    }
    const int listed = int(items.size());
    QJsonObject o{
        {S("ok"), true},
        {S("applied"), total > 0},
        {S("undoable"), false},
        {S("revision"), double(r.revision)},
        {S("imported"), QJsonObject{{S("files"), fileCount}, {S("folders"), folderCount}, {S("total"), total}}},
        {S("itemsListed"), listed},
        {S("truncated"), total > listed},
        {S("roots"), r.roots},
        {S("metadataPending"), int(r.pending.size())},
        {S("warnings"), r.warnings},
        {S("folderId"), strOrNull(r.folderId)},
    };
    if (list) {
        o.insert(S("items"), items);
    } else {
        o.insert(S("folders"), folders);
        o.insert(S("note"), S("%1 items were created: only counts, roots and folders are listed (pass listItems:true "
                              "for the items, limit caps them; list_bin_items gives the tree).").arg(total));
    }
    return o;
}

} // namespace

void MediaTools::importMedia(const QJsonObject &a, const CallContext &c, std::function<void(const QJsonObject &)> done)
{
    if (!m_edit) { done(err(S("no_project"), S("Tools are not available."))); return; }
    QJsonObject g = m_edit->readyError();
    if (!g.isEmpty()) { done(g); return; }
    ProjectBinModel *b = bin();
    BackendManager *be = backend();
    if (!b || !be) { done(err(S("engine_error"), S("Project bin not available."))); return; }

    const bool recursive = a.value(S("recursive")).toBool(true);
    const double waitS = a.contains(S("waitForMetadata_s")) ? a.value(S("waitForMetadata_s")).toDouble() : 10.0;

    // ---- target folder
    const QString folderId = a.value(S("folderId")).toString();
    const QJsonObject badFolder = folderError(b, S("folderId"), folderId);
    if (!badFolder.isEmpty()) { done(badFolder); return; }

    // ---- validate EVERYTHING first; any problem fails the whole call
    struct Entry { QString given, local; bool isDir = false; QStringList files; };
    QList<Entry> entries;
    QJsonArray problems;
    int problemCount = 0;
    auto addProblem = [&](const QJsonObject &p) {
        ++problemCount;
        if (problems.size() < kMaxProblems) problems.append(p);
    };
    const QHash<QString, QString> inBin = binPathIndex(b);
    QSet<QString> planned;   // every file of this call (files and folder contents)
    const QJsonArray paths = a.value(S("paths")).toArray();
    for (const QJsonValue &v : paths) {
        Entry en;
        en.given = v.toString();
        QString p = en.given.trimmed();
        if (p.startsWith(QLatin1String("file:"))) {
            p = QUrl(p).toLocalFile();
            if (p.isEmpty()) { addProblem(problem(en.given, S("invalid_url"), S("Not a usable file:// URL."))); continue; }
        }
        if (p.isEmpty() || p.startsWith(QLatin1Char('~')) || !QDir::isAbsolutePath(p)) {
            addProblem(problem(en.given, S("not_absolute"),
                               S("Give an absolute path (relative paths and ~ are not expanded).")));
            continue;
        }
        en.local = QDir::cleanPath(p);
        const QFileInfo fi(en.local);
        if (!fi.exists()) { addProblem(problem(en.given, S("not_found"), S("No such file or folder."))); continue; }
        if (!fi.isReadable()) { addProblem(problem(en.given, S("not_readable"), S("Not readable."))); continue; }
        en.isDir = fi.isDir();
        if (!en.isDir) {
            if (!b->isSupportedMediaFile(fi.fileName())) {
                addProblem(problem(en.given, S("unsupported_type"), S("Not a video, audio or image file the bin accepts.")));
                continue;
            }
            const QString existing = inBin.value(en.local);
            if (!existing.isEmpty()) {
                addProblem(problem(en.given, S("already_in_bin"), S("This file is already in the project bin."), existing));
                continue;
            }
            if (planned.contains(en.local)) {
                addProblem(problem(en.given, S("duplicate_in_call"), S("The same file is given twice in this call.")));
                continue;
            }
            planned.insert(en.local);
            en.files << en.local;
        } else {
            scanMedia(b, QDir(en.local), recursive, 0, &en.files);
            if (en.files.isEmpty()) {
                addProblem(problem(en.given, S("no_supported_media"),
                                   recursive ? S("No supported media anywhere under this folder.")
                                             : S("No supported media directly in this folder (recursive is false).")));
                continue;
            }
            for (const QString &f : std::as_const(en.files)) {
                const QString existing = inBin.value(f);
                if (!existing.isEmpty()) {
                    addProblem(problem(f, S("already_in_bin"), S("This file is already in the project bin."), existing, en.given));
                } else if (planned.contains(f)) {
                    addProblem(problem(f, S("duplicate_in_call"), S("The same file is given twice in this call."), QString(), en.given));
                }
                planned.insert(f);
            }
        }
        entries.append(en);
    }
    if (problemCount > 0) {
        QJsonObject d{{S("paths"), problems}, {S("problemCount"), problemCount}};
        if (problemCount > problems.size()) d.insert(S("listed"), int(problems.size()));
        done(err(S("invalid_argument"), S("%1 problem(s) in paths; nothing was imported (fix them and call again): %2 ...")
                            .arg(problemCount)
                            .arg(problems.isEmpty() ? QString() : problems.first().toObject().value(S("problem")).toString() + S(": ")
                                     + problems.first().toObject().value(S("path")).toString()),
                        d));
        return;
    }

    // ---- import (nothing below can fail the call; oddities become warnings)
    auto run = std::make_shared<ImportRun>();
    run->bin = b;
    run->folderId = folderId;
    run->revision = m_edit->revision();
    run->listGiven = a.contains(S("listItems"));
    run->listItems = a.value(S("listItems")).toBool(false);
    run->limit = a.contains(S("limit")) ? std::max(1, a.value(S("limit")).toInt(kListCap)) : kListCap;
    run->done = std::move(done);
    QObject *ctx = new QObject(this);
    run->ctx = ctx;

    auto finish = [run]() {
        if (run->finished) return;
        run->finished = true;
        if (run->ctx) run->ctx->deleteLater();
        if (!run->bin) { run->done(err(S("cancelled"), S("The project bin is gone."))); return; }
        QJsonObject r = importResult(*run);
        if (run->pending.size() > 0) {
            QJsonArray w = r.value(S("warnings")).toArray();
            w.append(S("%1 item(s) have no metadata yet (duration etc. show as null / metadataReady false); "
                       "add_clip refuses video/audio without a known length until it arrives, or give duration_s.")
                         .arg(run->pending.size()));
            r.insert(S("warnings"), w);
        }
        run->done(r);
    };
    connect(b, &ProjectBinModel::itemMetadataUpdated, ctx, [run, finish](const QString &id) {
        run->pending.remove(id);
        if (run->pending.isEmpty()) finish();
    });
    connect(b, &ProjectBinModel::itemMetadataFailed, ctx, [run, finish](const QString &id, const QString &) {
        run->pending.remove(id);
        if (run->pending.isEmpty()) finish();
    });

    int expectedFiles = 0;
    QStringList logItems;
    QStringList logPaths;
    for (const Entry &en : std::as_const(entries)) {
        expectedFiles += int(en.files.size());
        logPaths << en.local;
        QList<QPersistentModelIndex> created;
        QString rootId;
        if (en.isDir) {
            rootId = b->importFolderTree(QUrl::fromLocalFile(en.local).toString(), folderId, recursive);
            if (rootId.isEmpty()) {
                run->warnings.append(S("Nothing was imported from %1.").arg(en.local));
                continue;
            }
            const QModelIndex fx = b->indexFromItemId(rootId);
            if (fx.isValid()) collectSubtree(b, fx, &created);
        } else {
            const QString url = QUrl::fromLocalFile(en.local).toString();
            b->addFile(url, folderId);
            rootId = b->itemIdForPath(url);
            const QModelIndex fx = rootId.isEmpty() ? QModelIndex() : b->indexFromItemId(rootId);
            if (!fx.isValid()) {
                run->warnings.append(S("%1 was added but its bin item could not be found.").arg(en.local));
                continue;
            }
            created.append(QPersistentModelIndex(fx));
        }
        run->roots.append(QJsonObject{{S("path"), en.local}, {S("itemId"), rootId},
                                      {S("kind"), en.isDir ? S("folder") : S("file")}});
        for (const QPersistentModelIndex &pi : std::as_const(created)) {
            const QModelIndex ix(pi);
            run->items.append(pi);
            if (b->data(ix, ProjectBinModel::IsFolderRole).toBool()) continue;
            const QString id = b->data(ix, ProjectBinModel::IdRole).toString();
            const QString type = b->data(ix, ProjectBinModel::TypeRole).toString();
            if (type == QLatin1String("video") || type == QLatin1String("audio") || type == QLatin1String("image"))
                run->pending.insert(id);
            if (logItems.size() < 50)
                logItems << id + QLatin1Char('=') + b->data(ix, ProjectBinModel::NameRole).toString();
        }
    }
    int fileCount = 0;
    for (const QPersistentModelIndex &pi : std::as_const(run->items))
        if (pi.isValid() && !b->data(QModelIndex(pi), ProjectBinModel::IsFolderRole).toBool()) ++fileCount;
    if (fileCount < expectedFiles)
        run->warnings.append(S("%1 of %2 files were not imported (the bin's own import limits).")
                                 .arg(expectedFiles - fileCount).arg(expectedFiles));
    if (fileCount > int(logItems.size())) logItems << S("(+%1 more)").arg(fileCount - int(logItems.size()));

    // Operation log (AI attributed); a no-op unless debug logging is enabled in Settings.
    be->logOperationAlways(S("mcp_import_media"),
                     QVariantMap{{S("source"), c.source},
                                 {S("client"), c.clientName},
                                 {S("paths"), logPaths.join(S(" ; "))},
                                 {S("folderId"), folderId},
                                 {S("recursive"), recursive},
                                 {S("files"), fileCount},
                                 {S("items"), logItems.join(S(" ; "))}});

    if (run->pending.isEmpty() || !(waitS > 0)) { finish(); return; }
    auto *timer = new QTimer(ctx);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, ctx, [finish]() { finish(); });
    timer->start(int(std::min(waitS, 60.0) * 1000));
}

// ---------------------------------------------------------------- create_bin_folder / move_bin_items

QJsonObject MediaTools::createBinFolder(const QJsonObject &a, const CallContext &c)
{
    if (!m_edit) return err(S("no_project"), S("Tools are not available."));
    const QJsonObject g = m_edit->readyError();
    if (!g.isEmpty()) return g;
    ProjectBinModel *b = bin();
    BackendManager *be = backend();
    if (!b || !be) return err(S("engine_error"), S("Project bin not available."));
    const QString name = a.value(S("name")).toString().trimmed(), parentId = a.value(S("parentId")).toString();
    if (name.isEmpty() || name.size() > 200) return invalidArg(S("name is empty or longer than 200 characters."));
    const QJsonObject bad = folderError(b, S("parentId"), parentId);
    if (!bad.isEmpty()) return bad;
    const QModelIndex under = b->indexFromItemId(parentId.isEmpty() ? S("__filesystem__") : parentId);
    for (int i = 0; i < b->rowCount(under); ++i) {
        const QModelIndex ix = b->index(i, 0, under);
        if (b->data(ix, ProjectBinModel::IsFolderRole).toBool() && b->data(ix, ProjectBinModel::NameRole).toString() == name)
            return err(S("conflict"), S("There is a folder \"%1\" at that place already (details.itemId); nothing was created.").arg(name),
                       QJsonObject{{S("reason"), S("exists")}, {S("itemId"), b->data(ix, ProjectBinModel::IdRole).toString()}});
    }
    const QString id = b->addFolder(name, parentId);
    be->logOperationAlways(S("mcp_create_bin_folder"), QVariantMap{{S("source"), c.source}, {S("client"), c.clientName},
                                                                   {S("item"), id + QLatin1Char('=') + name}, {S("parentId"), parentId}});
    return QJsonObject{{S("ok"), true}, {S("applied"), true}, {S("undoable"), false}, {S("revision"), double(m_edit->revision())},
                       {S("itemId"), id}, {S("name"), name}, {S("parentId"), strOrNull(b->parentFolderId(id))}};
}

QJsonObject MediaTools::moveBinItems(const QJsonObject &a, const CallContext &c)
{
    if (!m_edit) return err(S("no_project"), S("Tools are not available."));
    const QJsonObject g = m_edit->readyError();
    if (!g.isEmpty()) return g;
    ProjectBinModel *b = bin();
    BackendManager *be = backend();
    if (!b || !be) return err(S("engine_error"), S("Project bin not available."));
    const QString folderId = a.value(S("folderId")).toString();
    const QJsonObject bad = folderError(b, S("folderId"), folderId);
    if (!bad.isEmpty()) return bad;
    const QStringList into = folderId.isEmpty() ? QStringList() : b->ancestorIds(folderId) << folderId;
    QStringList ids;
    for (const QJsonValue &v : a.value(S("itemIds")).toArray()) {
        const QString id = v.toString();
        const QModelIndex ix = b->indexFromItemId(id);
        if (!ix.isValid())
            return err(S("not_found"), S("No bin item %1 (list_bin_items shows the ids); nothing was moved.").arg(id), QJsonObject{{S("itemId"), id}});
        if (b->data(ix, ProjectBinModel::PseudoRole).toBool() || b->sectionOf(id) != QLatin1String("files"))
            return invalidArg(S("Bin item %1 is a group or in the Virtual / Timelines part: only files and folders under Filesystem can be moved; "
                                "nothing was moved.").arg(id));
        if (into.contains(id))
            return invalidArg(S("Folder %1 cannot be moved into itself or into a folder inside it; nothing was moved.").arg(id));
        ids << id;
    }
    QHash<QString, QString> from;
    for (const QString &id : std::as_const(ids)) from.insert(id, b->parentFolderId(id));
    // an undo step of the open timeline (TimelineStore.qml), named after the client
    UndoStack *history = m_edit->undoStack();
    if (history) history->setAttribution(S("ai"), c.clientName);
    const QStringList moved = b->moveItems(ids, folderId);
    if (history) history->setAttribution(S("user"), QString());
    QJsonArray items;
    QStringList logItems;
    for (const QString &id : moved) {
        const QString name = b->data(b->indexFromItemId(id), ProjectBinModel::NameRole).toString();
        items.append(QJsonObject{{S("itemId"), id}, {S("name"), name}, {S("fromFolderId"), strOrNull(from.value(id))}});
        logItems << id + QLatin1Char('=') + name + S(" from ") + (from.value(id).isEmpty() ? S("top") : from.value(id));
    }
    if (!moved.isEmpty())
        be->logOperationAlways(S("mcp_move_bin_items"), QVariantMap{{S("source"), c.source}, {S("client"), c.clientName},
                                                                    {S("folderId"), folderId}, {S("items"), logItems.join(S(" ; "))}});
    return QJsonObject{{S("ok"), true}, {S("applied"), !moved.isEmpty()}, {S("undoable"), !moved.isEmpty()}, {S("revision"), double(m_edit->revision())},
                       {S("folderId"), strOrNull(folderId)}, {S("moved"), int(moved.size())}, {S("items"), items}};
}

// ---------------------------------------------------------------- remove_bin_items

QJsonObject MediaTools::removeBinItems(const QJsonObject &a, const CallContext &c)
{
    if (!m_edit) return err(S("no_project"), S("Tools are not available."));
    QJsonObject g = m_edit->readyError();
    if (!g.isEmpty()) return g;
    ProjectBinModel *b = bin();
    BackendManager *be = backend();
    if (!b || !be) return err(S("engine_error"), S("Project bin not available."));

    // ---- validate everything first
    const QJsonArray given = a.value(S("itemIds")).toArray();
    QStringList ids;
    for (const QJsonValue &v : given) {
        const QString id = v.toString();
        const QModelIndex ix = b->indexFromItemId(id);
        if (!ix.isValid())
            return err(S("not_found"), S("No bin item %1 (list_bin_items shows the ids); nothing was removed.").arg(id),
                       QJsonObject{{S("itemId"), id}});
        if (b->data(ix, ProjectBinModel::PseudoRole).toBool())
            return invalidArg(S("Bin item %1 is one of the Filesystem / Virtual groups, which cannot be removed.").arg(id));
        if (!ids.contains(id)) ids << id;
    }
    // The subtree of every given item, children before their folder (so each
    // file's cache entry is dropped by its own removeItem(); ProjectBinModel
    // only unregisters the item it is called for).
    QList<QPersistentModelIndex> all;
    for (const QString &id : std::as_const(ids)) collectSubtree(b, b->indexFromItemId(id), &all);
    QStringList order;   // pre-order, de-duplicated (a folder and its own child may both be given)
    for (const QPersistentModelIndex &pi : std::as_const(all)) {
        const QString id = b->data(QModelIndex(pi), ProjectBinModel::IdRole).toString();
        if (!order.contains(id)) order << id;
    }
    // Used by timeline clips? Then nothing is removed.
    const QHash<QString, QStringList> used =
        McpBin::clipsByItem(b, m_edit->timelineState().value(S("clips")).toArray());
    QJsonArray blocking;
    QJsonArray blockClips, blockItems;
    for (const QString &id : std::as_const(order)) {
        const QStringList cl = used.value(id);
        if (cl.isEmpty()) continue;
        const QModelIndex ix = b->indexFromItemId(id);
        blocking.append(QJsonObject{{S("itemId"), id},
                                    {S("name"), b->data(ix, ProjectBinModel::NameRole).toString()},
                                    {S("clipIds"), QJsonArray::fromStringList(cl)}});
        blockItems.append(id);
        for (const QString &cid : cl) blockClips.append(cid);
    }
    if (!blocking.isEmpty())
        return err(S("conflict"),
                   S("%1 bin item(s) are used by timeline clips; nothing was removed. Delete those clips first "
                     "(details.clipIds) or leave the items in the bin.").arg(blocking.size()),
                   QJsonObject{{S("reason"), S("in_use")}, {S("clipIds"), blockClips}, {S("itemIds"), blockItems},
                               {S("items"), blocking}});

    // ---- remove (leaves first)
    struct Gone { QString id, name, kind, path; };
    QList<Gone> gone;
    for (const QString &id : std::as_const(order)) {
        const QModelIndex ix = b->indexFromItemId(id);
        Gone gi;
        gi.id = id;
        gi.name = b->data(ix, ProjectBinModel::NameRole).toString();
        gi.kind = b->data(ix, ProjectBinModel::IsFolderRole).toBool() ? S("folder") : S("file");
        gi.path = gi.kind == QLatin1String("file") ? localPathOf(b->data(ix, ProjectBinModel::PathRole).toString()) : QString();
        gone.append(gi);
    }
    for (int i = int(order.size()) - 1; i >= 0; --i) b->removeItem(order.at(i));

    int files = 0, folders = 0;
    QJsonArray listed;
    QStringList logItems;
    for (const Gone &gi : std::as_const(gone)) {
        (gi.kind == QLatin1String("folder") ? folders : files)++;
        if (listed.size() < kListCap)
            listed.append(QJsonObject{{S("itemId"), gi.id}, {S("name"), gi.name}, {S("kind"), gi.kind},
                                      {S("path"), strOrNull(gi.path)}});
        logItems << gi.id + QLatin1Char('=') + gi.name + (gi.path.isEmpty() ? QString() : QLatin1String(" (") + gi.path + QLatin1Char(')'));
    }
    be->logOperationAlways(S("mcp_remove_bin_items"),
                           QVariantMap{{S("source"), c.source},
                                       {S("client"), c.clientName},
                                       {S("requested"), ids.join(S(" ; "))},
                                       {S("files"), files},
                                       {S("folders"), folders},
                                       {S("items"), logItems.join(S(" ; "))}});
    return QJsonObject{
        {S("ok"), true},
        {S("applied"), !gone.isEmpty()},
        {S("undoable"), false},
        {S("revision"), double(m_edit->revision())},
        {S("removedItems"), QJsonObject{{S("files"), files}, {S("folders"), folders}, {S("total"), files + folders}}},
        {S("items"), listed},
        {S("itemsListed"), int(listed.size())},
        {S("truncated"), int(gone.size()) > int(listed.size())},
        {S("warnings"), QJsonArray()},
    };
}
