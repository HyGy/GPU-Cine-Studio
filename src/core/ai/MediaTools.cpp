#include "MediaTools.h"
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

const int kListCap = 200;          // items listed in an import result (the total is always given)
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
    o->insert(base + S("_s"), TimeFmt::secondsOfFrame(frame, fps));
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
    if (!ix.isValid()) return false;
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

QJsonObject binItemJson(ProjectBinModel *bin, const QModelIndex &ix, bool metadataReady)
{
    auto role = [&](int r) { return bin->data(ix, r); };
    const bool folder = role(ProjectBinModel::IsFolderRole).toBool();
    const QModelIndex parent = ix.parent();
    const bool parentIsItem = parent.isValid() && !bin->data(parent, ProjectBinModel::PseudoRole).toBool();
    QJsonObject o{
        {S("itemId"), role(ProjectBinModel::IdRole).toString()},
        {S("name"), role(ProjectBinModel::NameRole).toString()},
        {S("kind"), folder ? S("folder") : S("file")},
        {S("mediaType"), folder ? S("folder") : role(ProjectBinModel::TypeRole).toString()},
        {S("path"), folder ? QJsonValue(QJsonValue::Null) : strOrNull(localPathOf(role(ProjectBinModel::PathRole).toString()))},
        {S("parentId"), parentIsItem ? QJsonValue(bin->data(parent, ProjectBinModel::IdRole).toString())
                                     : QJsonValue(QJsonValue::Null)},
    };
    if (!folder) {
        const double d = TimeFmt::parseDuration(role(ProjectBinModel::DurationRole).toString());
        o.insert(S("hasVideo"), role(ProjectBinModel::VideoRole).toBool());
        o.insert(S("hasAudio"), role(ProjectBinModel::AudioRole).toBool());
        o.insert(S("duration_s"), d >= 0 ? QJsonValue(d) : QJsonValue(QJsonValue::Null));
        o.insert(S("metadataReady"), metadataReady);
    }
    return o;
}

// Pre-order walk of a bin folder's subtree (the folder itself first).
void collectSubtree(ProjectBinModel *bin, const QModelIndex &ix, QList<QPersistentModelIndex> *out)
{
    out->append(QPersistentModelIndex(ix));
    if (!bin->data(ix, ProjectBinModel::IsFolderRole).toBool()) return;
    for (int r = 0; r < bin->rowCount(ix); ++r) collectSubtree(bin, bin->index(r, 0, ix), out);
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
    const QJsonObject importSpec = ToolRegistry::loadSpec(S("import_media"));
    if (!importSpec.isEmpty())
        // waitForMetadata_s is at most 60 s; the registry's own timeout stays above it.
        registry->registerAsyncTool(importSpec, ToolRegistry::Mode::Exclusive,
                                    [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
                                        importMedia(a, c, std::move(done));
                                    },
                                    90000);
}

// ---------------------------------------------------------------- add_clip

QJsonObject MediaTools::addClip(const QJsonObject &a, const CallContext &c)
{
    if (!m_edit) return err(S("no_project"), S("Tools are not available."));
    QJsonObject g = m_edit->readyError();
    if (!g.isEmpty()) return g;
    ProjectBinModel *b = bin();
    if (!b) return err(S("engine_error"), S("Project bin not available."));

    const double fps = ToolRegistry::projectFps();
    TimeArg st, in, du;
    QJsonObject e = resolveTime(a, S("start"), fps, &st);
    if (!e.isEmpty()) return e;
    if (!st.given)
        return invalidArg(S("The start time is required: exactly one of start_s, start_tc or start_frame."));
    e = resolveTime(a, S("inPoint"), fps, &in);
    if (!e.isEmpty()) return e;
    e = resolveTime(a, S("duration"), fps, &du);
    if (!e.isEmpty()) return e;
    if (du.given && du.frame < 1) return invalidArg(S("The duration must be at least one frame."));

    const QString itemId = a.value(S("binItemId")).toString();
    BinInfo item;
    if (!binInfo(b, itemId, &item) || item.pseudo)
        return err(S("not_found"), S("No bin item %1 (list_bin_items shows the ids).").arg(itemId));
    if (item.folder)
        return invalidArg(S("Bin item %1 is a folder; give a file or title item.").arg(itemId));
    const bool isTitle = item.type == QLatin1String("title");
    const bool isStill = item.type == QLatin1String("image");
    const bool isMedia = item.type == QLatin1String("video") || item.type == QLatin1String("audio");
    if (!isTitle && !isStill && !isMedia)
        return invalidArg(S("Bin item %1 is not video, audio, image or a title (type %2).").arg(itemId, item.type));
    if (item.missing)
        return err(S("invalid_argument"), S("The file of bin item %1 is missing on disk (relink it first).").arg(itemId),
                   QJsonObject{{S("itemId"), itemId}, {S("missing"), true}});
    if ((isTitle || isStill) && in.frame != 0)
        return invalidArg(S("inPoint applies to video and audio files only; %1 has no source timeline.")
                              .arg(isTitle ? S("a title") : S("an image")));

    // Length: given, else the media's remaining length after inPoint (video /
    // audio), else 5 s (image, title).
    qint64 durFrames = du.frame;
    QJsonArray warnings;
    if (isMedia) {
        if (item.durationS < 0) {
            if (!du.given)
                return err(S("busy"),
                           S("The media length of %1 is not known yet (metadata still being read); retry shortly or "
                             "give duration_s.").arg(itemId),
                           QJsonObject{{S("reason"), S("metadata_pending")}, {S("retryAfterMs"), 500}});
            warnings.append(S("The media length is not known yet; the duration was not checked against it."));
        } else {
            const double avail = item.durationS - in.seconds;
            if (!du.given) {
                durFrames = qint64(std::floor(avail * fps + 1e-6));
                if (durFrames < 1)
                    return invalidArg(S("inPoint (%1 s) is at or beyond the end of the media (%2 s).")
                                          .arg(in.seconds).arg(item.durationS));
            } else if (du.seconds > avail + 1.5 / fps) {
                return invalidArg(S("inPoint %1 s + duration %2 s is longer than the media (%3 s).")
                                      .arg(in.seconds).arg(du.seconds).arg(item.durationS));
            }
        }
    } else if (!du.given) {
        durFrames = std::max<qint64>(1, TimeFmt::frameOf(kDefaultStillSeconds, fps));
    }

    EditCommands::AddClipSpec spec;
    spec.binItemId = itemId;
    spec.itemName = item.name;
    spec.itemPath = item.path;
    spec.isTitle = isTitle;
    spec.titleParams = item.titleParams;
    spec.hasVideo = item.hasVideo;
    spec.hasAudio = item.hasAudio;
    spec.trackId = a.value(S("trackId")).toString();
    spec.audioTrackId = a.value(S("audioTrackId")).toString();
    spec.startFrame = st.frame;
    spec.durationFrames = durFrames;
    spec.inPointFrame = in.frame;
    spec.fps = fps;

    QJsonObject r = m_edit->addClip(spec, editContext(c));
    if (!r.value(S("ok")).toBool()) return r;
    echoTime(&r, S("start"), st.frame, fps);
    echoTime(&r, S("duration"), durFrames, fps);
    echoTime(&r, S("inPoint"), in.frame, fps);
    r.insert(S("fps"), fps);
    r.insert(S("fpsText"), fpsText(fps));
    QJsonObject snapped;
    if (st.snapped) snapped.insert(S("start_s"), st.requestedSeconds);
    if (du.snapped) snapped.insert(S("duration_s"), du.requestedSeconds);
    if (in.snapped) snapped.insert(S("inPoint_s"), in.requestedSeconds);
    if (!snapped.isEmpty()) r.insert(S("snappedFrom"), snapped);
    QJsonArray w = r.value(S("warnings")).toArray();
    for (const QJsonValue &x : std::as_const(warnings)) w.append(x);
    r.insert(S("warnings"), w);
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
    bool finished = false;
    std::function<void(const QJsonObject &)> done;
    QPointer<QObject> ctx;
};

QJsonObject importResult(const ImportRun &r)
{
    QJsonArray items;
    int fileCount = 0, folderCount = 0;
    for (const QPersistentModelIndex &pi : r.items) {
        if (!pi.isValid()) continue;
        const QModelIndex ix(pi);
        const bool folder = r.bin->data(ix, ProjectBinModel::IsFolderRole).toBool();
        (folder ? folderCount : fileCount)++;
        if (items.size() < kListCap)
            items.append(binItemJson(r.bin, ix, !r.pending.contains(r.bin->data(ix, ProjectBinModel::IdRole).toString())));
    }
    const int total = fileCount + folderCount;
    QJsonObject o{
        {S("ok"), true},
        {S("applied"), total > 0},
        {S("undoable"), false},
        {S("revision"), double(r.revision)},
        {S("imported"), QJsonObject{{S("files"), fileCount}, {S("folders"), folderCount}, {S("total"), total}}},
        {S("items"), items},
        {S("itemsListed"), int(items.size())},
        {S("truncated"), total > int(items.size())},
        {S("roots"), r.roots},
        {S("metadataPending"), int(r.pending.size())},
        {S("warnings"), r.warnings},
        {S("folderId"), strOrNull(r.folderId)},
    };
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
    QString folderId = a.value(S("folderId")).toString();
    if (!folderId.isEmpty()) {
        const QModelIndex fx = b->indexFromItemId(folderId);
        if (!fx.isValid()) { done(err(S("not_found"), S("No bin folder %1 (list_bin_items shows the ids).").arg(folderId))); return; }
        if (!b->data(fx, ProjectBinModel::IsFolderRole).toBool()) {
            done(invalidArg(S("folderId %1 is not a folder.").arg(folderId)));
            return;
        }
        // "Virtual" (titles) takes no files.
        for (QModelIndex p = fx; p.isValid(); p = p.parent()) {
            if (b->data(p, ProjectBinModel::PseudoRole).toBool()
                && b->data(p, ProjectBinModel::NameRole).toString() == QLatin1String("Virtual")) {
                done(invalidArg(S("folderId %1 is inside the Virtual group, which only holds titles; use a folder "
                                  "under Filesystem (or omit folderId).").arg(folderId)));
                return;
            }
        }
    }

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
