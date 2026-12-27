#include "TimelineFile.h"
#include "LocalPath.h"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QSaveFile>
#include <QSet>
#include <QUuid>
#include <cmath>
#include <functional>

namespace {

const QString kFormat = QStringLiteral("gpu-cine-studio-timelines");
const int kMajor = 1, kMinor = 0;                       // of .gpucst
const int kProjectMajor = 1, kProjectMinor = 0;         // of .gpucs (main.qml: projectFormatVersion)
const qint64 kMaxEmbedded = 64 * 1024 * 1024;

QJsonObject fail(const QString &why) { return {{"ok", false}, {"error", why}}; }
QString newId(const char *prefix)
{
    return QLatin1String(prefix) + QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'));
}
QString str(const QJsonObject &o, const char *key) { return o.value(QLatin1String(key)).toString(); }
QJsonArray clipsOf(const QJsonObject &timeline) { return timeline.value("state").toObject().value("clips").toArray(); }
QString refOf(const QJsonObject &clip)
{
    return str(clip, "clipKind") == QLatin1String("timeline") ? str(clip, "timelineRef") : QString();
}
void addNote(QStringList &notes, const QString &s) { if (!notes.contains(s)) notes << s; }

// Calls fn(item) for every file or title of a bin tree; what it returns takes
// the item's place, an empty object removes it, and a folder left empty goes too.
QJsonArray mapBin(const QJsonArray &bin, const std::function<QJsonObject(const QJsonObject &)> &fn)
{
    QJsonArray out;
    for (const QJsonValue &v : bin) {
        QJsonObject o = v.toObject();
        if (str(o, "type") == QLatin1String("folder")) {
            const QJsonArray children = mapBin(o.value("children").toArray(), fn);
            if (children.isEmpty()) continue;
            o["children"] = children;
        } else {
            o = fn(o);
            if (o.isEmpty()) continue;
        }
        out << o;
    }
    return out;
}
void eachItem(const QJsonArray &bin, const std::function<void(const QJsonObject &)> &fn)
{
    mapBin(bin, [&fn](const QJsonObject &o) { fn(o); return o; });
}

// ---- files named by effects ------------------------------------------------

bool isFileKey(const QString &key) { return key == QLatin1String("lut-file") || key == QLatin1String("lut") || key == QLatin1String("location"); }

// Every file name in an effect list goes through fn (new name; the same = no change).
QJsonValue mapFileNames(const QJsonValue &v, const std::function<QString(const QString &)> &fn)
{
    if (v.isArray()) {
        QJsonArray a = v.toArray();
        for (int i = 0; i < a.size(); ++i) a[i] = mapFileNames(a.at(i), fn);
        return a;
    }
    if (!v.isObject()) return v;
    QJsonObject o = v.toObject();
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (isFileKey(it.key()) && it.value().isString()) {
            if (!it.value().toString().isEmpty()) it.value() = fn(it.value().toString());
        } else {
            it.value() = mapFileNames(it.value(), fn);
        }
    }
    return o;
}
QString mapEffectFiles(const QString &effects, const std::function<QString(const QString &)> &fn)
{
    if (!effects.contains(QLatin1String("\"lut-file\"")) && !effects.contains(QLatin1String("\"lut\"")) && !effects.contains(QLatin1String("\"location\""))) return effects;
    const QJsonDocument d = QJsonDocument::fromJson(effects.toUtf8());
    if (!d.isArray()) return effects;
    const QJsonArray before = d.array(), after = mapFileNames(before, fn).toArray();
    return after == before ? effects : QString::fromUtf8(QJsonDocument(after).toJson(QJsonDocument::Compact));
}
QStringList effectFiles(const QJsonArray &timelines)
{
    QStringList out;
    for (const QJsonValue &t : timelines)
        for (const QJsonValue &c : clipsOf(t.toObject()))
            mapEffectFiles(str(c.toObject(), "effects"), [&out](const QString &f) {
                if (!out.contains(f)) out << f;
                return f;
            });
    return out;
}
bool mayEmbed(const QString &path)
{
    static const QStringList kinds{"cube", "png", "jpg", "jpeg", "webp", "bmp", "tif", "tiff", "gif", "svg", "tga"};
    return kinds.contains(QFileInfo(path).suffix().toLower());
}

// ---- sources ---------------------------------------------------------------

QString relativeTo(const QString &dir, const QString &path)
{
    return dir.isEmpty() || !QDir::isAbsolutePath(path) ? QString() : QDir(dir).relativeFilePath(path);
}

// Every clip with a file gets the id of a bin item with that path; what the bin does not have is added to it.
void tieSources(QJsonArray &timelines, QJsonArray &bin)
{
    QHash<QString, QString> pathOf, idOf;
    eachItem(bin, [&](const QJsonObject &o) {
        const QString path = plainLocalPath(str(o, "path"));
        pathOf.insert(str(o, "id"), path);
        if (!path.isEmpty() && !idOf.contains(path)) idOf.insert(path, str(o, "id"));
    });
    for (int t = 0; t < timelines.size(); ++t) {
        QJsonObject tl = timelines[t].toObject(), state = tl.value("state").toObject();
        QJsonArray clips = state.value("clips").toArray();
        for (int i = 0; i < clips.size(); ++i) {
            QJsonObject c = clips[i].toObject();
            const QString path = plainLocalPath(str(c, "itemPath")), id = str(c, "sourceItemId");
            if (path.isEmpty()) {
                if (!pathOf.contains(id)) c["sourceItemId"] = "";
            } else if (pathOf.value(id) != path) {
                if (!idOf.contains(path)) {
                    const QString fresh = newId("item_");
                    idOf.insert(path, fresh);
                    pathOf.insert(fresh, path);
                    bin << QJsonObject{{"id", fresh}, {"type", c.value("hasVideo").toBool() ? "video" : "audio"},
                                       {"name", QFileInfo(path).fileName()}, {"path", path}};
                }
                c["sourceItemId"] = idOf.value(path);
            }
            clips[i] = c;
        }
        state["clips"] = clips;
        tl["state"] = state;
        timelines[t] = tl;
    }
}

qint64 sizeOf(const QJsonObject &item)
{
    QString s = str(item, "fileSize");
    if (s.isEmpty()) s = str(item.value("source").toObject(), "size");
    bool ok = false;
    const qint64 n = s.toLongLong(&ok);
    return ok && n > 0 ? n : -1;
}

// Where a file is now: at its place, else at the same place relative to one of
// `dirs`. A known size must fit; failing that the file at its old place is
// taken as it is (changed = true). "" = not found.
QString locate(const QString &path, const QString &relative, qint64 size, const QStringList &dirs, bool *changed = nullptr)
{
    const auto fits = [size](const QFileInfo &f) { return f.isFile() && (size < 0 || f.size() == size); };
    if (fits(QFileInfo(path))) return path;
    if (!relative.isEmpty() && !QDir::isAbsolutePath(relative))
        for (const QString &d : dirs) {
            const QString p = d.isEmpty() ? QString() : QDir::cleanPath(QDir(d).filePath(relative));
            if (!p.isEmpty() && fits(QFileInfo(p))) return p;
        }
    if (!QFileInfo(path).isFile()) return {};
    if (changed) *changed = true;
    return path;
}

// ---- checking ----------------------------------------------------------------

// "major.minor"; false: not one.
bool parseVersion(const QJsonValue &v, int &major, int &minor)
{
    const QStringList p = v.toVariant().toString().split(QLatin1Char('.'));
    bool a = false, b = true;
    major = p.value(0).toInt(&a);
    minor = p.size() > 1 ? p[1].toInt(&b) : 0;
    return a && b && major >= 0 && minor >= 0;
}

// "" or what is wrong with a timeline's records.
QString badState(const QJsonObject &timeline)
{
    if (!timeline.value("state").isObject()) return QStringLiteral("it has no content");
    const QJsonObject state = timeline.value("state").toObject();
    for (const char *key : {"tracks", "clips"})
        if (!state.value(QLatin1String(key)).isArray()) return QStringLiteral("its list of %1 is missing").arg(QLatin1String(key));
    QSet<QString> tracks, ids;
    for (const QJsonValue &v : state.value("tracks").toArray()) {
        const QString id = str(v.toObject(), "trackId"), type = str(v.toObject(), "type");
        if (id.isEmpty() || tracks.contains(id) || (type != QLatin1String("video") && type != QLatin1String("audio")))
            return QStringLiteral("a track is not readable");
        tracks.insert(id);
    }
    static const QStringList numbers{"startTime", "durationSeconds", "sourceOffset", "speed", "xPos", "transitionDuration", "transitionCutOffset",
                                     "transitionOriginalStartB", "transitionAudioTrimA", "transitionBorder", "nestedLength", "nestedCut"};
    static const QStringList texts{"clipId", "trackId", "itemName", "itemPath", "transitionType", "transitionOriginalBId", "linkGroupId",
                                   "linkedClipId", "sourceItemId", "waveformPath", "effects", "clipKind", "titleParams", "timelineRef"};
    static const QStringList flags{"hasVideo", "hasAudio", "hasTransition", "transitionInvert", "isLinked"};
    for (const QJsonValue &v : state.value("clips").toArray()) {
        const QJsonObject c = v.toObject();
        const QString id = str(c, "clipId");
        bool ok = !id.isEmpty() && !ids.contains(id) && tracks.contains(str(c, "trackId"))
                  && c.value("startTime").isDouble() && c.value("durationSeconds").isDouble();
        for (auto it = c.begin(); ok && it != c.end(); ++it)
            ok = (!numbers.contains(it.key()) || (it.value().isDouble() && std::isfinite(it.value().toDouble())))
                 && (!texts.contains(it.key()) || it.value().isString()) && (!flags.contains(it.key()) || it.value().isBool());
        if (!ok) return QStringLiteral("a clip is not readable (%1)").arg(id.isEmpty() ? QStringLiteral("without an id") : id);
        ids.insert(id);
    }
    return {};
}

// `keys` and every timeline inside them; all = id -> timeline.
QSet<QString> withInner(const QHash<QString, QJsonObject> &all, const QStringList &keys)
{
    QSet<QString> need;
    QStringList todo = keys;
    while (!todo.isEmpty()) {
        const QString k = todo.takeLast();
        if (need.contains(k) || !all.contains(k)) continue;
        need.insert(k);
        for (const QJsonValue &c : clipsOf(all.value(k)))
            if (const QString r = refOf(c.toObject()); !r.isEmpty()) todo << r;
    }
    return need;
}

// A project's clips that show timelines of further projects (its `linked` list): only
// the project itself knows how to read those. Returns how many were taken out.
int dropLinked(QJsonObject &timeline, const QSet<QString> &links)
{
    QJsonObject state = timeline.value("state").toObject();
    QJsonArray kept;
    QSet<QString> gone;
    int seen = 0;
    for (const QJsonValue &v : clipsOf(timeline)) {
        const QJsonObject c = v.toObject();
        if (!links.contains(refOf(c))) { kept << c; continue; }
        gone.insert(str(c, "clipId"));
        if (c.value("hasVideo").toBool() || str(c, "linkedClipId").isEmpty()) ++seen;       // picture and sound: one
    }
    if (gone.isEmpty()) return 0;
    for (int i = 0; i < kept.size(); ++i) {
        QJsonObject c = kept[i].toObject();
        if (!gone.contains(str(c, "transitionOriginalBId"))) continue;
        c["hasTransition"] = false;
        c["transitionOriginalBId"] = "";
        kept[i] = c;
    }
    state["clips"] = kept;
    timeline["state"] = state;
    return seen;
}

// "" or why the timelines cannot be inside each other the way they say.
QString badNesting(const QHash<QString, QJsonObject> &all)
{
    for (const QJsonObject &t : all) {
        QStringList inner;
        for (const QJsonValue &c : clipsOf(t))
            if (str(c.toObject(), "clipKind") == QLatin1String("timeline")) {
                const QString r = refOf(c.toObject());
                if (!all.contains(r)) return QStringLiteral("a timeline used in \"%1\" is missing").arg(str(t, "name"));
                inner << r;
            }
        if (withInner(all, inner).contains(str(t, "key"))) return QStringLiteral("\"%1\" contains itself").arg(str(t, "name"));
    }
    return {};
}

} // namespace

QJsonObject TimelineFile::write(const QJsonObject &project, const QStringList &ids, bool embed)
{
    QHash<QString, QJsonObject> all;
    for (const QJsonValue &t : project.value("timelines").toArray()) all.insert(str(t.toObject(), "id"), t.toObject());
    const QSet<QString> need = withInner(all, ids);
    if (need.isEmpty()) return fail(QStringLiteral("No timeline to export."));

    QStringList notes;
    QJsonArray timelines;
    for (const QJsonValue &v : project.value("timelines").toArray()) {
        const QJsonObject t = v.toObject();
        const QString id = str(t, "id");
        if (!need.contains(id)) continue;
        QJsonObject state = t.value("state").toObject();
        QJsonArray clips = state.value("clips").toArray();
        for (int i = 0; i < clips.size(); ++i) {
            QJsonObject c = clips[i].toObject();
            c["waveformPath"] = "";              // lies in this project's cache
            if (const QString r = refOf(c); !r.isEmpty() && !all.contains(r))
                return fail(QStringLiteral("The timeline inside \"%1\" is missing.").arg(str(t, "name")));
            clips[i] = c;
        }
        state["clips"] = clips;
        timelines << QJsonObject{{"id", id}, {"inner", !ids.contains(id)}, {"name", str(t, "name")}, {"comment", str(t, "comment")},
                                 {"settings", t.value("settings")}, {"state", state}};
    }

    QJsonArray bin = project.value("bin").toArray();
    tieSources(timelines, bin);
    QSet<QString> used;
    for (const QJsonValue &t : timelines)
        for (const QJsonValue &c : clipsOf(t.toObject())) used.insert(str(c.toObject(), "sourceItemId"));
    const QString dir = str(project, "dir");
    int away = 0;
    bin = mapBin(bin, [&](QJsonObject o) -> QJsonObject {
        if (!used.contains(str(o, "id"))) return {};
        if (str(o, "path").isEmpty()) return o;          // a title
        const QString path = plainLocalPath(str(o, "path"));
        const QFileInfo f(path);
        if (f.isFile()) o["fileSize"] = QString::number(f.size());
        else ++away;
        if (const QString r = relativeTo(dir, path); !r.isEmpty()) o["relativePath"] = r;
        return o;
    });
    if (away > 0) notes << QStringLiteral("%1 of the media files used are not on disk now.").arg(away);

    QJsonArray files;
    int embedded = 0;
    for (const QString &ref : effectFiles(timelines)) {
        const QString local = plainLocalPath(ref), path = QDir::isAbsolutePath(local) ? local : QDir(dir).filePath(local);
        QJsonObject o{{"ref", ref}, {"path", path}, {"relativePath", relativeTo(dir, path)}};
        QFile f(path);
        if (QFileInfo(path).isFile() && f.open(QIODevice::ReadOnly)) {
            o["size"] = QString::number(f.size());
            if (embed && mayEmbed(path) && f.size() <= kMaxEmbedded) {
                const QByteArray data = f.readAll();
                if (data.size() == f.size()) {
                    o["data"] = QString::fromLatin1(data.toBase64());
                    ++embedded;
                }
            }
            if (embed && !o.contains("data")) notes << QStringLiteral("\"%1\" is not a small LUT or image file: only its place is written.").arg(QFileInfo(path).fileName());
        } else {
            notes << QStringLiteral("\"%1\", used by an effect, is not on disk now.").arg(QFileInfo(path).fileName());
        }
        files << o;
    }
    if (!embed && !files.isEmpty())
        notes << QStringLiteral("LUT and overlay image files (%1) are not in the file, only where they are.").arg(files.size());

    const QJsonObject root{{"format", kFormat}, {"version", QStringLiteral("%1.%2").arg(kMajor).arg(kMinor)}, {"project", str(project, "name")},
                           {"timelines", timelines}, {"bin", bin}, {"files", files}};
    return {{"ok", true}, {"json", QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented))}, {"embedded", embedded},
            {"notes", QJsonArray::fromStringList(notes)}};
}

QJsonObject TimelineFile::read(const QByteArray &json, const QString &baseDir, const QString &projectDir)
{
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (!doc.isObject())
        return fail(QStringLiteral("The file is damaged or not a timeline file (%1).")
                        .arg(err.error == QJsonParseError::NoError ? QStringLiteral("unexpected content") : err.errorString()));
    const QJsonObject root = doc.object();
    const bool own = str(root, "format") == kFormat;
    const bool project = !own && root.value("projectSettings").isObject();
    if (!own && !project) return fail(QStringLiteral("This is not a timeline or project file of GPU Cine Studio."));

    int major = 0, minor = 0;
    // a project without a version is an early 1.0 one, as when it is opened
    const QJsonValue version = project && !root.contains("version") ? QJsonValue("1.0") : root.value("version");
    if (!parseVersion(version, major, minor)) return fail(QStringLiteral("The file is damaged: its version is not readable."));
    const int toMajor = own ? kMajor : kProjectMajor, toMinor = own ? kMinor : kProjectMinor;
    if (major > toMajor || (major == toMajor && minor > toMinor))
        return fail(QStringLiteral("This file was made by a newer version of GPU Cine Studio (format %1.%2; this version reads up to %3.%4).")
                        .arg(major).arg(minor).arg(toMajor).arg(toMinor));

    const QJsonObject ps = root.value("projectSettings").toObject();
    const QJsonValue listed = own ? root.value("timelines") : root.value("timelines").toObject().value("items");
    if (!listed.isArray() || listed.toArray().isEmpty()) return fail(QStringLiteral("There is no timeline in this file."));

    QStringList notes, media;
    QSet<QString> links;
    if (project)
        for (const QJsonValue &l : root.value("timelines").toObject().value("linked").toArray()) links.insert(str(l.toObject(), "id"));
    QJsonArray timelines;
    QHash<QString, QJsonObject> all;
    for (const QJsonValue &v : listed.toArray()) {
        QJsonObject t = v.toObject();
        const QString id = str(t, "id"), name = str(t, "name").trimmed();
        const QString shown = name.isEmpty() ? QStringLiteral("Timeline %1").arg(timelines.size() + 1) : name;
        if (id.isEmpty() || all.contains(id)) return fail(QStringLiteral("The file is damaged: a timeline has no id of its own."));
        if (const QString bad = badState(t); !bad.isEmpty())
            return fail(QStringLiteral("The file is damaged: in \"%1\" %2.").arg(shown, bad));
        if (const int n = links.isEmpty() ? 0 : dropLinked(t, links); n > 0)
            notes << QStringLiteral("In \"%1\", %2 that show%3 a linked timeline of another project %4 left out: link it here and place it again.")
                         .arg(shown, n == 1 ? QStringLiteral("1 clip") : QStringLiteral("%1 clips").arg(n), n == 1 ? QStringLiteral("s") : QString(),
                              n == 1 ? QStringLiteral("is") : QStringLiteral("are"));
        QJsonObject settings = t.value("settings").toObject();
        if (project) {                           // older projects: from the project's own settings
            for (const char *k : {"width", "height", "fps"})
                if (!settings.contains(QLatin1String(k))) settings[QLatin1String(k)] = ps.value("profile").toObject().value(QLatin1String(k));
            if (!settings.contains("fit")) settings["fit"] = ps.value("clipFitting");
        }
        const QJsonObject out{{"key", id}, {"inner", own && t.value("inner").toBool()}, {"name", shown},
                              {"comment", str(t, "comment")}, {"settings", settings}, {"state", t.value("state")}};
        all.insert(id, out);
        timelines << out;
    }
    if (const QString bad = badNesting(all); !bad.isEmpty()) return fail(QStringLiteral("The file is damaged: %1.").arg(bad));

    QJsonArray bin = own ? root.value("bin").toArray() : root.value("projectBin").toObject().value("sourceFiles").toArray();
    tieSources(timelines, bin);
    const QString home = own ? QString() : str(ps, "location");    // where a moved project's files were relative to
    const QStringList dirs = own ? QStringList{baseDir, projectDir} : QStringList{baseDir};

    QHash<QString, QString> moved;               // bin id -> the path the clips get
    QSet<QString> used;
    for (const QJsonValue &t : timelines)
        for (const QJsonValue &c : clipsOf(t.toObject())) used.insert(str(c.toObject(), "sourceItemId"));
    bin = mapBin(bin, [&](QJsonObject o) -> QJsonObject {
        if (!used.contains(str(o, "id"))) return {};
        const QString path = plainLocalPath(str(o, "path"));
        if (path.isEmpty()) return o;
        bool changed = false;
        const QString now = locate(path, own ? str(o, "relativePath") : relativeTo(home, path), sizeOf(o), dirs, &changed);
        if (changed) addNote(notes, QStringLiteral("\"%1\" is not the same file any more (its size changed).").arg(QFileInfo(path).fileName()));
        if (!now.isEmpty() && now != path) {
            o["path"] = now;
            moved.insert(str(o, "id"), now);
        }
        media << (now.isEmpty() ? path : now);
        return o;
    });
    if (!moved.isEmpty())
        for (int t = 0; t < timelines.size(); ++t) {
            QJsonObject tl = timelines[t].toObject(), state = tl.value("state").toObject();
            QJsonArray clips = state.value("clips").toArray();
            for (int i = 0; i < clips.size(); ++i) {
                QJsonObject c = clips[i].toObject();
                if (const auto m = moved.constFind(str(c, "sourceItemId")); m != moved.constEnd()) c["itemPath"] = *m;
                clips[i] = c;
            }
            state["clips"] = clips;
            tl["state"] = state;
            timelines[t] = tl;
        }

    // the files of the effects: listed in ours, looked up for a project
    QJsonArray files;
    QHash<QString, QJsonObject> listedFiles;
    for (const QJsonValue &f : root.value("files").toArray()) listedFiles.insert(str(f.toObject(), "ref"), f.toObject());
    for (const QString &ref : effectFiles(timelines)) {
        QJsonObject o = own ? listedFiles.value(ref) : QJsonObject();
        const QString local = plainLocalPath(ref);
        if (o.isEmpty()) {
            const QString path = QDir::isAbsolutePath(local) ? local : QDir(baseDir).filePath(local);
            o = {{"ref", ref}, {"path", path}, {"relativePath", relativeTo(home, path)}};
        }
        o["found"] = locate(str(o, "path"), str(o, "relativePath"), str(o, "size").isEmpty() ? -1 : str(o, "size").toLongLong(), dirs);
        files << o;
    }
    return {{"ok", true}, {"project", own ? str(root, "project") : str(ps, "name")}, {"timelines", timelines}, {"bin", bin}, {"files", files},
            {"media", QJsonArray::fromStringList(media)}, {"notes", QJsonArray::fromStringList(notes)}};
}

QJsonObject TimelineFile::plan(const QJsonObject &file, const QStringList &keys, const QJsonObject &target)
{
    QHash<QString, QJsonObject> all;
    for (const QJsonValue &t : file.value("timelines").toArray()) all.insert(str(t.toObject(), "key"), t.toObject());
    const QSet<QString> need = withInner(all, keys);
    if (need.isEmpty()) return fail(QStringLiteral("No timeline was chosen."));
    QStringList notes;

    // --- what the project has
    QHash<QString, QString> byPath, byTitle, byIdentity, folders;
    QHash<QString, QString> pathOf;
    const auto titleKey = [](const QJsonObject &o) { return str(o, "name") + QLatin1Char('\n') + str(o, "titleParams"); };
    // the same file at another place: name, size and length; "" = not known well enough
    const auto identity = [](const QJsonObject &o) {
        const qint64 size = sizeOf(o);
        const QString length = str(o.value("metadata").toObject(), "duration");
        return size < 0 || length.isEmpty() ? QString()
            : QFileInfo(plainLocalPath(str(o, "path"))).fileName() + QLatin1Char('\n') + QString::number(size) + QLatin1Char('\n') + length;
    };
    const std::function<void(const QJsonArray &, const QString &)> index = [&](const QJsonArray &bin, const QString &at) {
        for (const QJsonValue &v : bin) {
            const QJsonObject o = v.toObject();
            const QString id = str(o, "id"), type = str(o, "type");
            if (type == QLatin1String("folder")) {
                const QString here = at + QLatin1Char('\n') + str(o, "name");
                if (!folders.contains(here)) folders.insert(here, id);
                index(o.value("children").toArray(), here);
            } else if (type == QLatin1String("title")) {
                if (!byTitle.contains(titleKey(o))) byTitle.insert(titleKey(o), id);
            } else {
                const QString path = plainLocalPath(str(o, "path")), same = identity(o);
                if (!byPath.contains(path)) byPath.insert(path, id);
                pathOf.insert(id, str(o, "path"));
                if (!same.isEmpty() && !byIdentity.contains(same) && QFileInfo(path).isFile()) byIdentity.insert(same, id);
            }
        }
    };
    index(target.value("bin").toArray(), QString());

    // --- the sources: found again, or added in their folders
    QSet<QString> used;
    for (const QString &k : need)
        for (const QJsonValue &c : clipsOf(all.value(k))) used.insert(str(c.toObject(), "sourceItemId"));
    QHash<QString, QString> itemIds, itemPaths;          // the file's bin id -> the project's id; and path when it is another one
    QJsonArray add;
    const std::function<void(const QJsonArray &, const QString &, const QStringList &)> take =
        [&](const QJsonArray &bin, const QString &at, const QStringList &names) {
        for (const QJsonValue &v : bin) {
            QJsonObject o = v.toObject();
            const QString old = str(o, "id"), type = str(o, "type");
            if (type == QLatin1String("folder")) {
                take(o.value("children").toArray(), at + QLatin1Char('\n') + str(o, "name"), names + QStringList{str(o, "name")});
                continue;
            }
            if (!used.contains(old) || old.isEmpty()) continue;
            const bool title = type == QLatin1String("title");
            const QString path = plainLocalPath(str(o, "path"));
            QString id = title ? byTitle.value(titleKey(o)) : byPath.value(path);
            if (id.isEmpty() && !title && !QFileInfo(path).isFile()) {
                id = byIdentity.value(identity(o));
                if (!id.isEmpty()) {
                    itemPaths.insert(old, pathOf.value(id));
                    addNote(notes, QStringLiteral("\"%1\" is not at its old place: the same file in this project is used.").arg(QFileInfo(path).fileName()));
                }
            }
            if (id.isEmpty()) {
                QString parent, here;
                if (!title)
                    for (const QString &name : names) {
                        here += QLatin1Char('\n') + name;
                        if (!folders.contains(here)) {
                            const QString f = newId("folder_");
                            folders.insert(here, f);
                            add << QJsonObject{{"parent", parent}, {"item", QJsonObject{{"id", f}, {"type", "folder"}, {"name", name}, {"children", QJsonArray()}}}};
                        }
                        parent = folders.value(here);
                    }
                id = newId(title ? "title_" : "item_");
                o["id"] = id;
                o.remove("relativePath");
                o.remove("fileSize");
                add << QJsonObject{{"parent", parent}, {"item", o}};
                if (title) byTitle.insert(titleKey(o), id);
                else byPath.insert(path, id);
            }
            itemIds.insert(old, id);
        }
    };
    take(file.value("bin").toArray(), QString(), {});

    // --- the files of the effects
    QJsonArray chosen;
    for (const QString &k : need) chosen << all.value(k);
    const QStringList refs = effectFiles(chosen);
    QHash<QString, QString> fileOf;
    QStringList written;
    const auto undo = [&written](const QString &why) {
        for (const QString &w : written) QFile::remove(w);
        return fail(why);
    };
    for (const QJsonValue &v : file.value("files").toArray()) {
        const QJsonObject f = v.toObject();
        const QString ref = str(f, "ref"), name = QFileInfo(str(f, "path")).fileName();
        if (!refs.contains(ref)) continue;
        QString now = str(f, "found");
        if (now.isEmpty() && f.contains("data") && mayEmbed(name) && !str(target, "dir").isEmpty()) {
            const QByteArray data = QByteArray::fromBase64(str(f, "data").toLatin1());
            if (QString::number(data.size()) != str(f, "size") || data.size() > kMaxEmbedded)
                return undo(QStringLiteral("The file is damaged: the content of \"%1\" is not complete.").arg(name));
            const QDir dir(QDir(str(target, "dir")).filePath("Imported files"));
            const QFileInfo base(name);
            // one with the same content is used again, any other is left alone
            for (int n = 1; now.isEmpty(); ++n) {
                const QString p = dir.filePath(n == 1 ? name : QStringLiteral("%1 %2.%3").arg(base.completeBaseName()).arg(n).arg(base.suffix()));
                QFile there(p);
                if (there.exists()) {
                    if (there.size() == data.size() && there.open(QIODevice::ReadOnly) && there.readAll() == data) now = p;
                    continue;
                }
                QSaveFile out(p);
                if (!QDir().mkpath(dir.path()) || !out.open(QIODevice::WriteOnly) || out.write(data) != data.size() || !out.commit())
                    return undo(QStringLiteral("Could not write %1: %2").arg(p, out.errorString()));
                written << p;
                now = p;
            }
        }
        if (now.isEmpty()) {
            now = str(f, "path");
            addNote(notes, QStringLiteral("\"%1\", used by an effect, was not found: choose it again in the effect.").arg(name));
        }
        fileOf.insert(ref, now);
    }

    // --- the timelines, with new ids
    int nextId = std::max(1, target.value("nextId").toInt(1));
    QHash<QString, QString> timelineIds;
    QSet<QString> names;
    for (const QJsonValue &n : target.value("names").toArray()) names.insert(n.toString());
    for (const QJsonValue &t : file.value("timelines").toArray())
        if (const QString k = str(t.toObject(), "key"); need.contains(k)) timelineIds.insert(k, QStringLiteral("tl%1").arg(nextId++));
    QJsonArray timelines;
    for (const QJsonValue &v : file.value("timelines").toArray()) {
        const QJsonObject t = v.toObject();
        const QString key = str(t, "key");
        if (!need.contains(key)) continue;
        QJsonObject state = t.value("state").toObject();
        QJsonArray clips = state.value("clips").toArray();
        QHash<QString, QString> clipIds, groups;
        for (const QJsonValue &c : clips) clipIds.insert(str(c.toObject(), "clipId"), newId("clip_"));
        for (int i = 0; i < clips.size(); ++i) {
            QJsonObject c = clips[i].toObject();
            c["clipId"] = clipIds.value(str(c, "clipId"));
            for (const char *k : {"linkedClipId", "transitionOriginalBId"}) c[QLatin1String(k)] = clipIds.value(str(c, k));
            if (const QString g = str(c, "linkGroupId"); !g.isEmpty()) {
                if (!groups.contains(g)) groups.insert(g, newId("grp_"));
                c["linkGroupId"] = groups.value(g);
            }
            if (const QString r = refOf(c); !r.isEmpty()) c["timelineRef"] = timelineIds.value(r);
            const QString source = str(c, "sourceItemId");
            if (itemPaths.contains(source)) c["itemPath"] = itemPaths.value(source);
            c["sourceItemId"] = itemIds.value(source);
            c["waveformPath"] = "";
            c["effects"] = mapEffectFiles(str(c, "effects"), [&fileOf](const QString &f) { return fileOf.value(f, f); });
            clips[i] = c;
        }
        state["clips"] = clips;
        // a name that is taken says where the new one is from
        const QString plain = str(t, "name"), from = str(file, "project");
        const QString marked = from.isEmpty() ? plain + QStringLiteral(" (imported)") : QStringLiteral("%1 (%2)").arg(plain, from);
        QString name = plain;
        for (int n = 1; names.contains(name); ++n) name = n == 1 ? marked : QStringLiteral("%1 %2").arg(marked).arg(n);
        names.insert(name);
        timelines << QJsonObject{{"id", timelineIds.value(key)}, {"inner", !keys.contains(key)}, {"name", name}, {"comment", str(t, "comment")},
                                 {"settings", t.value("settings")}, {"state", state}};
    }
    return {{"ok", true}, {"timelines", timelines}, {"nextId", nextId}, {"bin", add}, {"notes", QJsonArray::fromStringList(notes)}};
}
