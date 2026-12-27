#include "OtioFormat.h"
#include "FrameRate.h"
#include "LocalPath.h"
#include "MediaTimecode.h"

#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QSet>
#include <QUrl>
#include <QUuid>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace {

const QString kMeta = QStringLiteral("gpu-cine-studio");
const QString kSchema = QStringLiteral("OTIO_SCHEMA");
const int kMaxDepth = 32;

// ---- writing -------------------------------------------------------------

QJsonObject rt(double value, double rate)
{
    return {{kSchema, "RationalTime.1"}, {"value", value}, {"rate", rate}};
}
QJsonObject range(double start, double duration, double rate)
{
    return {{kSchema, "TimeRange.1"}, {"start_time", rt(start, rate)}, {"duration", rt(duration, rate)}};
}
QJsonObject item(const char *schema, const QString &name)
{
    return {{kSchema, schema}, {"name", name}, {"metadata", QJsonObject()}, {"source_range", QJsonValue::Null},
            {"effects", QJsonArray()}, {"markers", QJsonArray()}, {"enabled", true}};
}
QJsonObject ours(const QJsonObject &o) { return {{kMeta, o}}; }

struct Placed { QJsonObject clip; qint64 s = 0, e = 0, src = 0; };
double speedOf(const QJsonObject &clip)
{
    const double v = clip.value("speed").toDouble(1.0);
    return v > 0.0 ? v : 1.0;
}

// ---- reading -------------------------------------------------------------

double seconds(const QJsonValue &v)
{
    const QJsonObject o = v.toObject();
    const double rate = o.value("rate").toDouble();
    const double s = rate > 0.0 ? o.value("value").toDouble() / rate : 0.0;
    return std::isfinite(s) ? s : 0.0;
}
bool isKind(const QJsonObject &o, const char *kind)
{
    return o.value(kSchema).toString().startsWith(QLatin1String(kind) + QLatin1Char('.'));
}

struct Reader {
    QString baseDir;
    QStringList notes;
    QStringList media;
    QHash<QString, MediaTimecode::Start> tc;
    // Timelines inside timelines. `known`: a timeline's id in the file (ours) or
    // its content (others') -> its key in the result. `inner`: read so far.
    QHash<QString, QString> known;
    QHash<QString, double> lengths;       // key -> seconds, of the inner ones read
    QJsonArray inner;
    int depth = 0;

    void note(const QString &s) { if (!notes.contains(s)) notes << s; }

    MediaTimecode::Start timecode(const QString &path)
    {
        auto it = tc.constFind(path);
        if (it == tc.constEnd()) it = tc.insert(path, MediaTimecode::read(path));
        return *it;
    }

    static QString newId(const char *prefix)
    {
        return QLatin1String(prefix) + QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'));
    }
};

struct InClip {
    QJsonObject o;          // the finished clip record
    double start = 0, dur = 0, src = 0;
    double speed = 1;
    double head = 0;        // media before src, as long as it plays
    double tail = 0;        // media after the end; infinity = unknown
};

// The rate the timeline counts in: the first duration found, depth first.
double findRate(const QJsonObject &o, int depth = 0)
{
    if (depth > kMaxDepth) return 0.0;
    const double r = o.value("source_range").toObject().value("duration").toObject().value("rate").toDouble();
    if (r > 0.0) return r;
    for (const QJsonValue &c : o.value("children").toArray()) {
        const double x = findRate(c.toObject(), depth + 1);
        if (x > 0.0) return x;
    }
    return 0.0;
}

QString fpsText(double rate)
{
    int n = 0, d = 1;
    if (!FrameRate::parse(QString::number(rate, 'f', 3), n, d)) return QStringLiteral("25");
    return d == 1 ? QString::number(n) : QString::number(double(n) / d, 'f', d == 1001 ? 2 : 3);
}

QJsonObject mediaRef(const QJsonObject &clip)
{
    if (clip.contains("media_references")) {
        const QJsonObject refs = clip.value("media_references").toObject();
        return refs.value(clip.value("active_media_reference_key").toString("DEFAULT_MEDIA")).toObject();
    }
    return clip.value("media_reference").toObject();      // Clip.1
}

QJsonObject blankClip()
{
    return {{"hasTransition", false}, {"transitionDuration", 0}, {"transitionType", ""},
            {"transitionCutOffset", 0}, {"transitionOriginalBId", ""}, {"transitionOriginalStartB", 0},
            {"transitionAudioTrimA", 0}, {"linkGroupId", ""}, {"linkedClipId", ""}, {"isLinked", false},
            {"sourceItemId", ""}, {"waveformPath", ""}, {"effects", ""}, {"clipKind", ""}, {"titleParams", ""}};
}

QString readInner(Reader &r, const QJsonObject &nested, double fps, const QJsonObject &outerSettings, double &length);

// The speed the effects of a clip ask for (LinearTimeWarp: its length in the track stays, the media it shows
// is that x time_scalar); what cannot be played here is noted.
double readSpeed(Reader &r, const QJsonObject &c)
{
    double speed = 1.0;
    const QString name = c.value("name").toString();
    for (const QJsonValue &v : c.value("effects").toArray()) {
        const QJsonObject e = v.toObject();
        if (isKind(e, "LinearTimeWarp")) speed *= e.value("time_scalar").toDouble(1.0);
        else if (isKind(e, "FreezeFrame") || isKind(e, "TimeEffect")) r.note(QStringLiteral("Frozen pictures and changing speeds are not supported: \"%1\" plays at normal speed.").arg(name));
        else r.note(QStringLiteral("Effects of other programs were left out."));
    }
    if (speed >= 0.1 - 1e-9 && speed <= 10.0 + 1e-9) return speed;
    r.note(QStringLiteral("\"%1\" plays at normal speed: only 10% - 1000% forwards is supported.").arg(name));
    return 1.0;
}

QVector<InClip> readTrack(Reader &r, const QJsonObject &track, const QString &trackId, bool audio, double fps,
                          const QJsonObject &settings)
{
    QVector<InClip> out;
    double cursor = 0.0;
    int prev = -1;                    // index in out of the clip that touches the cursor
    QJsonObject pending;              // the transition waiting for its second clip
    for (const QJsonValue &v : track.value("children").toArray()) {
        const QJsonObject c = v.toObject();
        if (isKind(c, "Transition")) {
            if (prev >= 0) pending = c;
            else r.note(QStringLiteral("A fade from an empty place was left out."));
            continue;
        }
        QJsonObject sr = c.value("source_range").toObject();
        const QJsonObject ref = mediaRef(c);
        const QJsonObject avail = ref.value("available_range").toObject();
        if (sr.isEmpty()) sr = avail;
        double dur = seconds(sr.value("duration"));
        // a timeline inside this one: its key, "" = none (or too deep)
        const bool nested = isKind(c, "Stack") || isKind(c, "Track");
        double innerLength = 0.0;
        const QString innerKey = nested ? readInner(r, c, fps, settings, innerLength) : QString();
        if (nested && sr.isEmpty()) dur = innerLength;
        if (dur <= 0.0) { pending = {}; continue; }
        if (!isKind(c, "Clip") && innerKey.isEmpty()) {
            if (!isKind(c, "Gap"))
                r.note(QStringLiteral("\"%1\" could not be read: an empty place.").arg(c.value("name").toString()));
            if (!pending.isEmpty()) r.note(QStringLiteral("A fade to an empty place was left out."));
            pending = {};
            prev = -1;
            cursor += dur;
            continue;
        }

        InClip k;
        const QJsonObject mine = c.value("metadata").toObject().value(kMeta).toObject().value("clip").toObject();
        k.o = mine.isEmpty() ? blankClip() : mine;
        const QString path = isKind(ref, "ExternalReference") ? mediaPathOf(ref.value("target_url").toString(), r.baseDir) : QString();
        const QString kind = k.o.value("clipKind").toString();
        if (innerKey.isEmpty() && (kind == QLatin1String("timeline") || (path.isEmpty() && kind.isEmpty()))) {
            r.note(QStringLiteral("\"%1\" has no media file: an empty place.").arg(c.value("name").toString()));
            pending = {};
            prev = -1;
            cursor += dur;
            continue;
        }
        double s = seconds(sr.value("start_time"));
        double origin = seconds(avail.value("start_time"));
        if (avail.isEmpty() && !path.isEmpty()) {
            const MediaTimecode::Start t = r.timecode(path);
            if (t.valid && t.frames / t.rate <= s + 0.5 / fps) origin = t.frames / t.rate;
        }
        k.src = std::max(0.0, s - origin);
        k.speed = readSpeed(r, c);
        k.head = k.src / k.speed;
        const double media = nested ? innerLength : seconds(avail.value("duration"));
        k.tail = media > 0.0 ? std::max(0.0, (media - k.src) / k.speed - dur) : std::numeric_limits<double>::infinity();
        if (path.isEmpty() && !nested) { k.head = std::numeric_limits<double>::infinity(); k.tail = k.head; }
        k.start = cursor;
        k.dur = dur;
        k.o.remove("speed");
        if (std::fabs(k.speed - 1.0) > 1e-6) k.o["speed"] = k.speed;

        k.o["clipId"] = Reader::newId("clip_");
        k.o["trackId"] = trackId;
        k.o["itemPath"] = path;
        if (mine.isEmpty()) {
            QString name = c.value("name").toString();
            if (name.isEmpty()) name = QFileInfo(path).fileName();
            k.o["itemName"] = name;
        }
        if (nested) {
            k.o["clipKind"] = "timeline";
            k.o["timelineRef"] = innerKey;
            k.o["nestedLength"] = innerLength;
        }
        k.o["hasVideo"] = !audio;
        k.o["hasAudio"] = audio || mine.value("hasAudio").toBool();     // a picture clip may say its file has sound
        k.o["sourceItemId"] = "";
        for (const auto &key : {"transitionType", "transitionOriginalBId", "linkedClipId"}) k.o[QLatin1String(key)] = "";
        for (const auto &key : {"transitionDuration", "transitionCutOffset", "transitionOriginalStartB", "transitionAudioTrimA"})
            k.o[QLatin1String(key)] = 0;
        k.o["hasTransition"] = false;
        k.o["isLinked"] = false;
        if (!path.isEmpty() && !r.media.contains(path)) r.media << path;

        cursor += dur;
        if (!pending.isEmpty() && prev >= 0) {
            InClip &a = out[prev];
            const auto frames = [fps](double x) { return std::floor(x * fps + 1e-4) / fps; };
            const double in = frames(std::min({seconds(pending.value("in_offset")), k.head, a.dur - 1.0 / fps}));
            const double ou = frames(std::min({seconds(pending.value("out_offset")), a.tail, k.dur - 1.0 / fps}));
            if (std::max(in, 0.0) + std::max(ou, 0.0) > 0.5 / fps) {
                const double i = std::max(in, 0.0), o = std::max(ou, 0.0), cut = k.start;
                a.dur += o;
                a.tail -= o;
                k.start -= i;
                k.src -= i * k.speed;
                k.dur += i;
                k.head -= i;
                const QJsonObject tm = pending.value("metadata").toObject().value(kMeta).toObject();
                a.o["hasTransition"] = true;
                a.o["transitionDuration"] = i + o;
                // our cut may lie between two frames, OTIO's cannot
                const double exact = tm.value("cutOffset").toDouble(i);
                a.o["transitionCutOffset"] = std::fabs(exact - i) < 0.51 / fps ? exact : i;
                a.o["transitionType"] = audio ? QStringLiteral("crossfade") : tm.value("type").toString("crossfade");
                a.o["transitionOriginalBId"] = k.o["clipId"];
                a.o["transitionOriginalStartB"] = cut;
                if (tm.contains("border")) a.o["transitionBorder"] = tm.value("border");
                if (tm.contains("invert")) a.o["transitionInvert"] = tm.value("invert");
                if (tm.isEmpty() && pending.value("transition_type").toString() != QLatin1String("SMPTE_Dissolve"))
                    r.note(QStringLiteral("Transitions of other programs became dissolves."));
            } else {
                r.note(QStringLiteral("A transition without spare media at the cut was left out."));
            }
        }
        pending = {};
        prev = out.size();
        out << k;
    }
    if (!pending.isEmpty()) r.note(QStringLiteral("A fade to an empty place was left out."));
    return out;
}

double lengthOf(const QJsonObject &state)
{
    double end = 0.0;
    for (const QJsonValue &v : state.value("clips").toArray())
        end = std::max(end, v.toObject().value("startTime").toDouble() + v.toObject().value("durationSeconds").toDouble());
    return end;
}

// `outerSettings` / `outerFps`: for a timeline inside another one, which has the size and rate of the outer one.
QJsonObject readTimeline(Reader &r, const QJsonObject &tl, const QJsonObject &outerSettings = {}, double outerFps = 0.0)
{
    const QJsonObject mine = tl.value("metadata").toObject().value(kMeta).toObject();
    const QJsonObject stack = tl.value("tracks").toObject();
    double fps = findRate(stack);
    if (fps <= 0.0) fps = tl.value("global_start_time").toObject().value("rate").toDouble();
    if (outerFps > 0.0) fps = outerFps;
    if (fps <= 0.0) fps = 25.0;
    QJsonObject settings = outerSettings.isEmpty() ? mine.value("settings").toObject() : outerSettings;
    if (settings.isEmpty()) settings["fps"] = fpsText(fps);

    QVector<QJsonObject> video, audio;
    for (const QJsonValue &v : stack.value("children").toArray()) {
        QJsonObject t = v.toObject();
        if (!isKind(t, "Track"))         // a bare clip in the stack = a track of one clip
            t = {{kSchema, "Track.1"}, {"kind", "Video"}, {"children", QJsonArray{v}}};
        const QString kind = t.value("kind").toString("Video");
        if (kind == QLatin1String("Audio")) audio << t;
        else if (kind == QLatin1String("Video")) video << t;
        else r.note(QStringLiteral("A track of the unknown kind \"%1\" was left out.").arg(kind));
    }

    QJsonArray tracks;
    QVector<InClip> clips;
    const auto addTrack = [&](const QJsonObject &t, const QString &id, bool isAudio) {
        QJsonObject o = t.value("metadata").toObject().value(kMeta).toObject().value("track").toObject();
        if (o.isEmpty())
            o = {{"name", t.value("name").toString() == id ? QString() : t.value("name").toString()},
                 {"disabled", !t.value("enabled").toBool(true)}, {"hidden", false}, {"muted", false},
                 {"volume", 1.0}, {"solo", false}, {"pan", 0.0}, {"locked", false}};
        o["trackId"] = id;
        o["type"] = isAudio ? "audio" : "video";
        tracks << o;
        clips += readTrack(r, t, id, isAudio, fps, settings);
    };
    // OTIO: bottom video track first; ours: top first (V2, V1, A1, A2)
    for (int i = video.size() - 1; i >= 0; --i) addTrack(video[i], QStringLiteral("V%1").arg(i + 1), false);
    if (video.isEmpty()) addTrack({}, QStringLiteral("V1"), false);
    for (int i = 0; i < audio.size(); ++i) addTrack(audio[i], QStringLiteral("A%1").arg(i + 1), true);
    if (audio.isEmpty()) addTrack({}, QStringLiteral("A1"), true);

    // Links: our own groups; between other clips a picture and a sound of the same file at the same place.
    QMap<QString, QVector<int>> groups;
    for (int i = 0; i < clips.size(); ++i) {
        const QString g = clips[i].o.value("linkGroupId").toString();
        if (!g.isEmpty()) groups[g] << i;
        clips[i].o["linkGroupId"] = "";
    }
    const auto link = [&](int a, int b) {
        const QString g = Reader::newId("grp_");
        for (const auto &p : {std::pair<int, int>(a, b), std::pair<int, int>(b, a)}) {
            clips[p.first].o["linkGroupId"] = g;
            clips[p.first].o["linkedClipId"] = clips[p.second].o["clipId"];
            clips[p.first].o["isLinked"] = true;
        }
    };
    for (const QVector<int> &g : groups)
        if (g.size() == 2) link(g[0], g[1]);
    if (mine.isEmpty()) {
        QHash<QString, QVector<int>> sounds;
        const auto key = [&](const InClip &c) {
            return c.o.value("itemPath").toString() + c.o.value("timelineRef").toString() + QLatin1Char('|') + QString::number(std::llround(c.start * fps))
                   + QLatin1Char('|') + QString::number(std::llround((c.start + c.dur) * fps))
                   + QLatin1Char('|') + QString::number(std::llround(c.src * fps));
        };
        for (int i = 0; i < clips.size(); ++i)
            if (clips[i].o.value("hasAudio").toBool()) sounds[key(clips[i])] << i;
        for (int i = 0; i < clips.size(); ++i) {
            if (!clips[i].o.value("hasVideo").toBool()) continue;
            auto it = sounds.find(key(clips[i]));
            if (it != sounds.end() && !it->isEmpty()) link(i, it->takeFirst());
        }
    }

    QJsonArray arr;
    double total = 0.0;
    for (InClip &c : clips) {
        c.o["startTime"] = c.start;
        c.o["durationSeconds"] = c.dur;
        c.o["sourceOffset"] = c.src;
        c.o["xPos"] = c.start * 50.0;
        total = std::max(total, c.start + c.dur);
        arr << c.o;
    }
    QJsonObject state{{"tracks", tracks}, {"clips", arr}, {"pixelsPerSecond", 50}, {"totalSeconds", std::max(120.0, total)},
                      {"masterVolume", mine.value("masterVolume").toDouble(1.0)}, {"rippleAllTracks", false}};
    if (const QJsonArray g = mine.value("timelineGrade").toArray(); !g.isEmpty()) state["timelineGrade"] = g;
    return {{"name", tl.value("name").toString()}, {"comment", mine.value("comment").toString()},
            {"settings", settings}, {"state", state}};
}

// The timeline inside a track (a Stack; a Track is one of a single track) ->
// its key, read once however often it is used: ours are told apart by their
// id, other programs' by their content (the picture and the sound of one place
// are written as two equal stacks). A timeline that is also in the file by
// itself is that one.
QString readInner(Reader &r, const QJsonObject &nested, double fps, const QJsonObject &outerSettings, double &length)
{
    const QJsonObject mine = nested.value("metadata").toObject().value(kMeta).toObject().value("timeline").toObject();
    const bool single = isKind(nested, "Track");
    const QString id = mine.value("id").toString();
    const QString what = !id.isEmpty() ? QLatin1String("id:") + id
        : QLatin1String("content:") + nested.value("name").toString() + QLatin1Char('\n')
          + QString::fromUtf8(QJsonDocument(nested.value("children").toArray()).toJson(QJsonDocument::Compact));
    QString key = r.known.value(what);
    if (r.lengths.contains(key)) { length = r.lengths.value(key); return key; }
    if (r.depth >= kMaxDepth) return {};
    ++r.depth;
    const QJsonObject tl{{"name", nested.value("name")}, {"metadata", ours(mine)},
                         {"tracks", single ? QJsonObject{{"children", QJsonArray{nested}}} : nested}};
    QJsonObject t = readTimeline(r, tl, outerSettings, fps);
    --r.depth;
    length = lengthOf(t.value("state").toObject());
    if (length <= 0.0) return {};
    if (key.isEmpty()) {
        key = QStringLiteral("inner%1").arg(r.inner.size());
        r.known.insert(what, key);
        t["key"] = key;
        t["inner"] = true;
        r.inner << t;
    }
    r.lengths.insert(key, length);
    return key;
}

// Clips that would put a timeline into itself (a broken file) go.
void dropCircles(Reader &r, QJsonArray &timelines)
{
    QHash<QString, QStringList> uses;
    for (const QJsonValue &t : timelines)
        for (const QJsonValue &c : t.toObject().value("state").toObject().value("clips").toArray())
            if (const QString ref = c.toObject().value("timelineRef").toString(); !ref.isEmpty())
                uses[t.toObject().value("key").toString()] << ref;
    const auto reaches = [&uses](const QString &from, const QString &to) {
        QStringList todo{from};
        QSet<QString> seen;
        while (!todo.isEmpty()) {
            const QString k = todo.takeLast();
            if (k == to) return true;
            if (seen.contains(k)) continue;
            seen.insert(k);
            todo += uses.value(k);
        }
        return false;
    };
    for (int i = 0; i < timelines.size(); ++i) {
        QJsonObject t = timelines[i].toObject(), state = t.value("state").toObject();
        const QString key = t.value("key").toString();
        QJsonArray keep;
        const QJsonArray clips = state.value("clips").toArray();
        for (const QJsonValue &c : clips) {
            const QString ref = c.toObject().value("timelineRef").toString();
            if (ref.isEmpty() || !reaches(ref, key)) keep << c;
        }
        if (keep.size() == clips.size()) continue;
        r.note(QStringLiteral("\"%1\" contained itself: that place is empty.").arg(t.value("name").toString()));
        uses[key].clear();
        for (const QJsonValue &c : keep)
            if (const QString ref = c.toObject().value("timelineRef").toString(); !ref.isEmpty()) uses[key] << ref;
        state["clips"] = keep;
        t["state"] = state;
        timelines[i] = t;
    }
}

void collect(const QJsonObject &o, QVector<QJsonObject> &out, int depth = 0)
{
    if (depth > kMaxDepth) return;
    if (isKind(o, "Timeline")) out << o;
    else if (isKind(o, "SerializableCollection"))
        for (const QJsonValue &c : o.value("children").toArray()) collect(c.toObject(), out, depth + 1);
    else if (isKind(o, "Stack"))
        out << QJsonObject{{kSchema, "Timeline.1"}, {"name", o.value("name")}, {"tracks", o}};
}

} // namespace

QJsonObject OtioFormat::write(const QJsonArray &timelines, const QJsonObject &media, const QString &projectName,
                              double defaultFps)
{
    if (timelines.isEmpty()) return {{"ok", false}, {"error", "No timeline to export."}};
    QStringList notes;
    const auto note = [&notes](const QString &s) { if (!notes.contains(s)) notes << s; };
    QHash<QString, MediaTimecode::Start> tc;

    QHash<QString, QJsonObject> byId;
    for (const QJsonValue &tv : timelines) byId.insert(tv.toObject().value("id").toString(), tv.toObject());
    const auto timelineMeta = [](const QJsonObject &t) {
        const QJsonObject state = t.value("state").toObject();
        QJsonObject m{{"id", t.value("id").toString()}, {"settings", t.value("settings")}, {"comment", t.value("comment").toString()},
                      {"masterVolume", state.value("masterVolume").toDouble(1.0)}};
        if (const QJsonArray g = state.value("timelineGrade").toArray(); !g.isEmpty()) m["timelineGrade"] = g;
        return m;
    };
    QString error;
    // The tracks of a timeline. within: the timelines this one is inside of, itself included.
    std::function<QJsonObject(const QJsonObject &, double, const QStringList &)> stackOf;
    stackOf = [&](const QJsonObject &t, double fps, const QStringList &within) -> QJsonObject {
        const QJsonObject state = t.value("state").toObject();
        const auto fr = [fps](double s) { return qint64(std::llround(s * fps)); };
        if (!state.value("timelineGrade").toArray().isEmpty())
            note(QStringLiteral("The grade of the whole timeline: other programs show the picture without it."));

        QHash<QString, QVector<Placed>> byTrack;
        for (const QJsonValue &cv : state.value("clips").toArray()) {
            const QJsonObject c = cv.toObject();
            Placed p{c, fr(c.value("startTime").toDouble()),
                     fr(c.value("startTime").toDouble() + c.value("durationSeconds").toDouble()),
                     fr(c.value("sourceOffset").toDouble())};
            if (p.e > p.s) byTrack[c.value("trackId").toString()] << p;
        }

        QJsonArray videoTracks, audioTracks;
        for (const QJsonValue &trv : state.value("tracks").toArray()) {
            const QJsonObject tr = trv.toObject();
            const QString id = tr.value("trackId").toString();
            const bool audio = tr.value("type").toString() == QLatin1String("audio");
            QVector<Placed> list = byTrack.value(id);
            std::sort(list.begin(), list.end(), [](const Placed &a, const Placed &b) { return a.s < b.s; });

            QJsonArray children;
            qint64 cursor = 0;
            for (int i = 0; i < list.size(); ++i) {
                Placed &p = list[i];
                QJsonObject trans;
                if (i + 1 < list.size() && list[i + 1].s < p.e) {
                    Placed &b = list[i + 1];
                    const qint64 end = p.e, start = b.s;
                    const double cutOffset = p.clip.contains("transitionCutOffset") ? p.clip.value("transitionCutOffset").toDouble()
                                                                                   : double(end - start) / fps / 2.0;
                    const qint64 lo = std::max(p.s + 1, start), hi = std::min(end, b.e - 1);
                    if (lo > hi) {
                        error = QStringLiteral("Two clips on track %1 cover each other.").arg(id);
                        return {};
                    }
                    const qint64 cut = std::clamp(start + fr(cutOffset), lo, hi);
                    p.e = cut;
                    b.src += std::llround((cut - start) * speedOf(b.clip));
                    b.s = cut;
                    if (p.clip.value("hasTransition").toBool()) {
                        const QString type = p.clip.value("transitionType").toString();
                        QJsonObject m{{"type", type}, {"cutOffset", cutOffset}};
                        if (p.clip.contains("transitionBorder")) m["border"] = p.clip.value("transitionBorder");
                        if (p.clip.contains("transitionInvert")) m["invert"] = p.clip.value("transitionInvert");
                        trans = {{kSchema, "Transition.1"}, {"name", type}, {"metadata", ours(m)}, {"enabled", true},
                                 {"transition_type", "SMPTE_Dissolve"}, {"in_offset", rt(cut - start, fps)},
                                 {"out_offset", rt(end - cut, fps)}};
                        if (!audio && !type.isEmpty() && type != QLatin1String("crossfade")
                            && type != QLatin1String("dissolve"))
                            note(QStringLiteral("Wipes: other programs show a dissolve."));
                    }
                }
                if (p.s > cursor) {
                    QJsonObject gap = item("Gap.1", QString());
                    gap["source_range"] = range(0, p.s - cursor, fps);
                    children << gap;
                }

                const QJsonObject &c = p.clip;
                const QString path = plainLocalPath(c.value("itemPath").toString());
                QString shown = c.value("itemName").toString();
                if (audio && shown.endsWith(QLatin1String(" (Audio)"))) shown.chop(8);      // our own mark
                const QString inner = c.value("clipKind").toString() == QLatin1String("timeline") ? c.value("timelineRef").toString() : QString();
                QJsonObject clip = item("Clip.2", shown);
                QJsonObject ref, innerMeta;
                double origin = 0.0;
                if (!inner.isEmpty()) {
                    // the whole inner timeline, as every program that knows nested sequences expects it
                    if (!byId.contains(inner) || within.contains(inner)) {
                        error = QStringLiteral("The timeline inside \"%1\" is missing.").arg(t.value("name").toString());
                        return {};
                    }
                    const QJsonObject it = byId.value(inner);
                    clip = stackOf(it, fps, within + QStringList{inner});
                    if (!error.isEmpty()) return {};
                    clip["name"] = it.value("name");
                    innerMeta = timelineMeta(it);
                } else if (path.isEmpty()) {
                    ref = {{kSchema, "MissingReference.1"}, {"name", c.value("itemName")}, {"metadata", QJsonObject()},
                           {"available_range", QJsonValue::Null}};
                    note(QStringLiteral("Titles: other programs show an empty clip."));
                } else {
                    auto it = tc.constFind(path);
                    if (it == tc.constEnd()) it = tc.insert(path, MediaTimecode::read(path));
                    if (it->valid)
                        origin = std::fabs(it->rate - fps) < 0.001 ? double(it->frames) : std::round(it->frames / it->rate * fps);
                    const double len = media.value(c.value("itemPath").toString()).toObject().value("duration").toDouble();
                    ref = {{kSchema, "ExternalReference.1"}, {"name", QFileInfo(path).fileName()}, {"metadata", QJsonObject()},
                           {"target_url", path},      // DaVinci Resolve does not find file:// URLs
                           {"available_range", QJsonValue::Null}};
                    // the real length may be a fraction shorter than the clip's own rounding
                    if (len > 0.0) ref["available_range"] = range(origin, std::max(fr(len), p.src + qint64(std::llround((p.e - p.s) * speedOf(c)))), fps);
                }
                clip["source_range"] = range(origin + p.src, p.e - p.s, fps);
                if (const double speed = speedOf(c); speed != 1.0)
                    clip["effects"] = QJsonArray{QJsonObject{{kSchema, "LinearTimeWarp.1"}, {"name", "Speed"}, {"effect_name", "LinearTimeWarp"},
                                                             {"metadata", QJsonObject()}, {"enabled", true}, {"time_scalar", speed}}};
                if (inner.isEmpty()) {
                    clip["media_references"] = QJsonObject{{"DEFAULT_MEDIA", ref}};
                    clip["active_media_reference_key"] = "DEFAULT_MEDIA";
                }
                QJsonObject keep = c;
                for (const auto &k : {"clipId", "trackId", "startTime", "durationSeconds", "sourceOffset", "xPos", "itemPath",
                                      "sourceItemId", "waveformPath", "linkedClipId", "isLinked", "hasTransition",
                                      "transitionDuration", "transitionType", "transitionCutOffset", "transitionOriginalBId",
                                      "transitionOriginalStartB", "transitionAudioTrimA", "transitionBorder", "transitionInvert",
                                      "timelineRef", "nestedLength", "speed"})
                    keep.remove(QLatin1String(k));
                QJsonObject meta{{"clip", keep}};
                if (!inner.isEmpty()) meta["timeline"] = innerMeta;
                clip["metadata"] = ours(meta);
                const QString fx = c.value("effects").toString();
                if (!fx.isEmpty() && fx != QLatin1String("[]"))
                    note(QStringLiteral("Effects, position / zoom and colour grades: other programs show the clip without them."));
                children << clip;
                if (!trans.isEmpty()) children << trans;
                cursor = p.e;
            }

            QJsonObject track = item("Track.1", tr.value("name").toString().isEmpty() ? id : tr.value("name").toString());
            track["kind"] = audio ? "Audio" : "Video";
            track["children"] = children;
            const bool off = tr.value("disabled").toBool() || (audio ? tr.value("muted").toBool() : tr.value("hidden").toBool());
            track["enabled"] = !off;
            QJsonObject keep = tr;
            keep.remove("trackId");
            keep.remove("type");
            track["metadata"] = ours({{"track", keep}});
            if (audio && std::fabs(tr.value("volume").toDouble(1.0) - 1.0) > 1e-6)
                note(QStringLiteral("Track volume: other programs play the original level."));
            if (audio) audioTracks << track;
            else videoTracks.prepend(track);          // ours: top first; OTIO: bottom first
        }

        QJsonObject stack = item("Stack.1", QStringLiteral("tracks"));
        QJsonArray children = videoTracks;
        for (const QJsonValue &a : audioTracks) children << a;
        stack["children"] = children;
        return stack;
    };

    QJsonArray out;
    for (const QJsonValue &tv : timelines) {
        const QJsonObject t = tv.toObject();
        if (t.value("inner").toBool()) continue;          // only there for the timelines that use it
        int num = 0, den = 1;
        if (!FrameRate::parse(t.value("settings").toObject().value("fps").toVariant().toString(), num, den)
            && !FrameRate::parse(QString::number(defaultFps, 'f', 3), num, den)) { num = 25; den = 1; }
        const double fps = double(num) / den;
        const QJsonObject stack = stackOf(t, fps, {t.value("id").toString()});
        if (!error.isEmpty()) return {{"ok", false}, {"error", error}};
        out << QJsonObject{{kSchema, "Timeline.1"}, {"name", t.value("name")}, {"global_start_time", rt(0, fps)},
                           {"tracks", stack}, {"metadata", ours(timelineMeta(t))}};
    }
    if (out.isEmpty()) return {{"ok", false}, {"error", "No timeline to export."}};
    const QJsonObject root = out.size() == 1 ? out[0].toObject()
        : QJsonObject{{kSchema, "SerializableCollection.1"}, {"name", projectName}, {"metadata", QJsonObject()}, {"children", out}};
    return {{"ok", true}, {"json", QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented))},
            {"notes", QJsonArray::fromStringList(notes)}};
}

QJsonObject OtioFormat::read(const QByteArray &json, const QString &baseDir)
{
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (!doc.isObject())
        return {{"ok", false}, {"error", QStringLiteral("Not an OpenTimelineIO file (%1).").arg(err.errorString())}};
    QVector<QJsonObject> found;
    collect(doc.object(), found);
    if (found.isEmpty()) return {{"ok", false}, {"error", "There is no timeline in this file."}};
    Reader r;
    r.baseDir = baseDir;
    QJsonArray timelines;
    const auto idOf = [](const QJsonObject &t) { return t.value("metadata").toObject().value(kMeta).toObject().value("id").toString(); };
    for (int i = 0; i < found.size(); ++i)
        if (const QString id = idOf(found[i]); !id.isEmpty()) r.known.insert(QLatin1String("id:") + id, QStringLiteral("t%1").arg(i));
    for (int i = 0; i < found.size(); ++i) {
        QJsonObject t = readTimeline(r, found[i]);
        t["key"] = QStringLiteral("t%1").arg(i);
        t["inner"] = false;
        timelines << t;
    }
    for (const QJsonValue &t : r.inner) timelines << t;
    dropCircles(r, timelines);
    return {{"ok", true}, {"timelines", timelines}, {"media", QJsonArray::fromStringList(r.media)},
            {"notes", QJsonArray::fromStringList(r.notes)}};
}
