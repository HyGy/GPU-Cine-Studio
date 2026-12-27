#include "FcpxmlFormat.h"
#include "FrameRate.h"
#include "LocalPath.h"
#include "MediaTimecode.h"

#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <QVector>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <numeric>
#include <QPointF>
#include <QSizeF>

namespace {

const int kMaxDepth = 32;

QString str(const QJsonObject &o, const char *key) { return o.value(QLatin1String(key)).toString(); }
QString newId(const char *prefix)
{
    return QLatin1String(prefix) + QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'));
}
bool isImage(const QString &path)
{
    static const QStringList kinds{"png", "jpg", "jpeg", "bmp", "gif", "tif", "tiff", "webp"};
    return kinds.contains(QFileInfo(path).suffix().toLower());
}
bool isSound(const QString &path)
{
    static const QStringList kinds{"mp3", "wav", "flac", "aac", "ogg", "m4a", "wma", "opus", "aiff", "aif", "ac3", "caf"};
    return kinds.contains(QFileInfo(path).suffix().toLower());
}

// The size (pixels) of a w x h picture in a W x H frame before any zoom: adjust-conform.
QSizeF conformed(double w, double h, double W, double H, const QString &type)
{
    const double k = type == QLatin1String("fill") ? std::max(W / w, H / h) : type == QLatin1String("none") ? 1.0 : std::min(W / w, H / h);
    return {w * k, h * k};
}

// One element; attributes in the order given.
struct Node {
    QString name;
    QVector<QPair<QString, QString>> attrs;
    QVector<std::shared_ptr<Node>> children;

    bool has(const char *key) const { return std::any_of(attrs.begin(), attrs.end(), [key](const auto &a) { return a.first == QLatin1String(key); }); }
    QString get(const char *key, const QString &def = QString()) const
    {
        for (const auto &a : attrs) if (a.first == QLatin1String(key)) return a.second;
        return def;
    }
    Node &set(const char *key, const QString &value)
    {
        for (auto &a : attrs) if (a.first == QLatin1String(key)) { a.second = value; return *this; }
        attrs.append({QLatin1String(key), value});
        return *this;
    }
    std::shared_ptr<Node> add(const char *child) { children << std::make_shared<Node>(Node{QLatin1String(child), {}, {}}); return children.last(); }
    const Node *child(const char *kind) const
    {
        for (const auto &c : children) if (c->name == QLatin1String(kind)) return c.get();
        return nullptr;
    }
};
using NodeP = std::shared_ptr<Node>;
NodeP make(const char *name) { return std::make_shared<Node>(Node{QLatin1String(name), {}, {}}); }

// ---- writing -------------------------------------------------------------

// A time in seconds as a fraction.
struct Time {
    qint64 n = 0, d = 1;
    Time(qint64 num = 0, qint64 den = 1)
    {
        const qint64 g = std::gcd(num, den);
        n = g ? num / g : 0;
        d = g ? den / g : 1;
    }
    Time operator+(const Time &o) const
    {
        const qint64 l = std::lcm(d, o.d);
        return {n * (l / d) + o.n * (l / o.d), l};
    }
    Time scaled(qint64 k) const { return {n * k, d}; }
    QString text() const { return d == 1 ? QStringLiteral("%1s").arg(n) : QStringLiteral("%1/%2s").arg(n).arg(d); }
};

struct Rate {
    int num = 25, den = 1;
    double fps() const { return double(num) / den; }
    Time frames(qint64 f) const { return {f * den, num}; }
    qint64 count(double seconds) const { return std::llround(seconds * num / den); }
};

// A clip as it is written: frames of its timeline, cut in the middle of a transition.
struct Placed {
    QJsonObject clip;
    qint64 s = 0, e = 0, src = 0;       // src: of the media
    double speed() const { const double v = clip.value("speed").toDouble(1.0); return v > 0.0 ? v : 1.0; }
    bool blend = false;                 // a dissolve to the next one:
    qint64 in = 0, out = 0;             // frames before / after the cut
    bool off = false;                   // on a hidden or muted track
    double gain = 1.0;
    int partner = -1;                   // index of the sound written with this picture
    bool taken = false;                 // a sound that is
};

QString decibel(double gain) { return QString::number(gain > 0.0 ? std::max(-96.0, 20.0 * std::log10(gain)) : -96.0, 'f', 2) + QStringLiteral("dB"); }

// Only what XML allows.
QString clean(QString s)
{
    s.remove(QRegularExpression(QStringLiteral("[\\x00-\\x08\\x0B\\x0C\\x0E-\\x1F\\x{FFFE}\\x{FFFF}]")));
    return s;
}
void put(QXmlStreamWriter &w, const Node &n)
{
    if (n.children.isEmpty()) w.writeEmptyElement(n.name);
    else w.writeStartElement(n.name);
    for (const auto &a : n.attrs) w.writeAttribute(a.first, clean(a.second));
    if (n.children.isEmpty()) return;
    for (const auto &c : n.children) put(w, *c);
    w.writeEndElement();
}

struct Writer {
    QHash<QString, QJsonObject> byId;                    // timelines
    QJsonObject media;
    QStringList notes;
    QString error;
    NodeP resources = make("resources");
    QHash<QString, QString> formats, assets, sequences;  // what -> resource id
    QHash<QString, Time> starts;                         // path -> the time its first frame has
    QString dissolve, crossfade;                         // effect ids
    int ids = 0;

    void note(const QString &s) { if (!notes.contains(s)) notes << s; }
    QString id() { return QStringLiteral("r%1").arg(++ids); }

    QString format(int w, int h, const Rate &r)
    {
        const QString key = QStringLiteral("%1x%2@%3/%4").arg(w).arg(h).arg(r.num).arg(r.den);
        if (!formats.contains(key)) {
            formats.insert(key, id());
            resources->add("format")->set("id", formats.value(key)).set("frameDuration", Time(r.den, r.num).text())
                .set("width", QString::number(w)).set("height", QString::number(h));
        }
        return formats.value(key);
    }

    // soundOnly: the file as one without a picture. DaVinci Resolve shows the picture of a video
    // file's clip in spite of srcEnable="audio".
    QString asset(const QString &itemPath, const QString &sequenceFormat, bool soundOnly = false)
    {
        const QString path = plainLocalPath(itemPath), key = (soundOnly ? QStringLiteral("sound:") : QStringLiteral("all:")) + path;
        if (assets.contains(key)) return assets.value(key);
        const QJsonObject m = media.value(itemPath).toObject();
        const bool sound = isSound(path), image = isImage(path);
        const bool hasVideo = !soundOnly && m.value("hasVideo").toBool(!sound), hasAudio = soundOnly || m.value("hasAudio").toBool(!image);
        Rate own;
        QString fmt = sequenceFormat;
        const bool known = FrameRate::parse(m.value("fps").toVariant().toString(), own.num, own.den);
        const int w = m.value("width").toInt(), h = m.value("height").toInt();
        if (hasVideo && w > 0 && h > 0 && (known || image)) {
            if (!image) fmt = format(w, h, own);
            else {                       // a still has a size and no rate
                fmt = id();
                resources->add("format")->set("id", fmt).set("name", "FFVideoFormatRateUndefined")
                    .set("width", QString::number(w)).set("height", QString::number(h));
            }
        }
        const MediaTimecode::Start tc = MediaTimecode::read(path);
        Time start;
        if (tc.valid) {
            Rate r;
            if (FrameRate::parse(QString::number(tc.rate, 'f', 3), r.num, r.den)) start = r.frames(tc.frames);
        }
        starts.insert(path, start);
        const QString a = id();
        assets.insert(key, a);
        Node &n = *resources->add("asset");
        n.set("id", a).set("name", QFileInfo(path).completeBaseName()).set("start", start.text());
        const double seconds = m.value("duration").toDouble();
        if (image) n.set("duration", "0s");
        else if (seconds > 0.0) n.set("duration", (known ? own.frames(own.count(seconds)) : Time(std::llround(seconds * 1000), 1000)).text());
        if (hasVideo) n.set("hasVideo", "1").set("format", fmt);
        if (hasAudio) n.set("hasAudio", "1");
        n.add("media-rep")->set("kind", "original-media").set("src", QString::fromLatin1(QUrl::fromLocalFile(path).toEncoded()));
        return a;
    }

    void sequence(Node &parent, const QJsonObject &timeline, const QStringList &within);
    QString compound(const QString &inner, const QStringList &within)
    {
        if (sequences.contains(inner)) return sequences.value(inner);
        if (!byId.contains(inner) || within.contains(inner)) {
            error = QStringLiteral("A timeline inside another one is missing.");
            return {};
        }
        NodeP n = make("media");
        sequence(*n, byId.value(inner), within + QStringList{inner});       // its own resources come first
        const QString r = id();
        n->attrs = {{"id", r}, {"name", str(byId.value(inner), "name")}};
        resources->children << n;
        sequences.insert(inner, r);
        return r;
    }
    NodeP blend(const Time &offset, const Time &duration, bool video, bool audio)
    {
        NodeP t = make("transition");
        t->set("name", "Cross Dissolve").set("offset", offset.text()).set("duration", duration.text());
        const auto filter = [&](const char *kind, QString &effect, const char *name, const char *uid) {
            if (effect.isEmpty()) {
                effect = id();
                resources->add("effect")->set("id", effect).set("name", QLatin1String(name)).set("uid", QLatin1String(uid));
            }
            t->add(kind)->set("ref", effect).set("name", QLatin1String(name));
        };
        if (video) filter("filter-video", dissolve, "Cross Dissolve", "FxPlug:4731E73A-8DAC-4113-9A30-AE85B1761265");
        if (audio) filter("filter-audio", crossfade, "Audio Crossfade", "FFAudioTransition");
        return t;
    }
    // The volume effects of a clip together; notes what cannot go along.
    double gainOf(const QJsonObject &clip, bool audio)
    {
        double g = 1.0;
        for (const QJsonValue &v : QJsonDocument::fromJson(str(clip, "effects").toUtf8()).array()) {
            const QJsonObject e = v.toObject();
            if (audio && str(e, "type") == QLatin1String("volume")) {
                const QJsonValue x = e.value("params").toObject().value("volume");
                if (!e.value("enabled").toBool(true)) continue;
                if (x.isDouble()) g *= x.toDouble();
                else note(QStringLiteral("Volume keyframes are left out."));
            } else if (str(e, "type") != QLatin1String("transform")) {           // that one: place()
                note(QStringLiteral("Effects and colour grades are left out."));
            }
        }
        return g;
    }
    // Position and Zoom. Ours: the rectangle of the picture in pixels. There: its middle from the middle
    // of the frame in percent of the frame's height (up is plus), and a factor on the size that fits.
    void place(Node &n, const QJsonObject &clip, double W, double H)
    {
        for (const QJsonValue &v : QJsonDocument::fromJson(str(clip, "effects").toUtf8()).array()) {
            const QJsonObject e = v.toObject(), q = e.value("params").toObject();
            if (str(e, "type") != QLatin1String("transform") || !e.value("enabled").toBool(true)) continue;
            double r[4];
            const char *keys[] = {"fposx", "fposy", "fwidth", "fheight"};
            for (int i = 0; i < 4; ++i) {
                if (q.value(QLatin1String(keys[i])).isObject()) { note(QStringLiteral("Position / zoom keyframes are left out.")); return; }
                r[i] = q.value(QLatin1String(keys[i])).toDouble();
            }
            const bool nested = str(clip, "clipKind") == QLatin1String("timeline");
            const QJsonObject m = media.value(str(clip, "itemPath")).toObject();
            const double w = nested ? W : m.value("width").toDouble(), h = nested ? H : m.value("height").toDouble();
            if (w <= 0 || h <= 0 || r[2] <= 0 || r[3] <= 0) {
                if (r[0] != 0 || r[1] != 0 || r[2] > 0 || r[3] > 0) note(QStringLiteral("Position / zoom is left out where the size of the picture is not known."));
                return;
            }
            const QSizeF fit = conformed(w, h, W, H, "fit");
            const auto pair = [](double a, double b) { return QString::number(a, 'g', 9) + QLatin1Char(' ') + QString::number(b, 'g', 9); };
            n.add("adjust-conform")->set("type", "fit");
            n.add("adjust-transform")->set("position", pair((r[0] + r[2] / 2 - W / 2) / H * 100, (H / 2 - r[1] - r[3] / 2) / H * 100))
                .set("scale", pair(r[2] / fit.width(), r[3] / fit.height())).set("anchor", "0 0");
            return;
        }
    }
};

void Writer::sequence(Node &parent, const QJsonObject &timeline, const QStringList &within)
{
    const QJsonObject state = timeline.value("state").toObject(), settings = timeline.value("settings").toObject();
    Rate rate;
    FrameRate::parse(settings.value("fps").toVariant().toString(), rate.num, rate.den);
    int width = settings.value("width").toVariant().toInt(), height = settings.value("height").toVariant().toInt();
    for (const QJsonValue &c : state.value("clips").toArray()) {       // Automatic: a source's size
        if (width > 0 && height > 0) break;
        const QJsonObject m = media.value(str(c.toObject(), "itemPath")).toObject();
        width = m.value("width").toInt();
        height = m.value("height").toInt();
    }
    if (width <= 0 || height <= 0) { width = 1920; height = 1080; }
    const QString fmt = format(width, height, rate);

    // --- the clips of every track, meeting at their cuts
    QVector<QVector<Placed>> videos, audios;             // bottom first; A1 first
    for (const QJsonValue &tv : state.value("tracks").toArray()) {
        const QJsonObject track = tv.toObject();
        const bool audio = str(track, "type") == QLatin1String("audio");
        const bool off = track.value("disabled").toBool() || track.value(audio ? "muted" : "hidden").toBool();
        QVector<Placed> list;
        bool titles = false;
        for (const QJsonValue &cv : state.value("clips").toArray()) {
            const QJsonObject c = cv.toObject();
            if (str(c, "trackId") != str(track, "trackId")) continue;
            Placed p;
            p.clip = c;
            p.s = rate.count(c.value("startTime").toDouble());
            p.e = rate.count(c.value("startTime").toDouble() + c.value("durationSeconds").toDouble());
            p.src = rate.count(c.value("sourceOffset").toDouble());
            p.off = off;
            if (p.e <= p.s) continue;
            if (str(c, "clipKind") == QLatin1String("title") || (str(c, "itemPath").isEmpty() && str(c, "clipKind") != QLatin1String("timeline"))) {
                titles = true;
                p.clip = {};
            }
            list << p;
        }
        if (titles) note(QStringLiteral("Titles (and dissolves to or from them) are left out: an empty place."));
        std::sort(list.begin(), list.end(), [](const Placed &a, const Placed &b) { return a.s < b.s; });
        for (int i = 0; i < list.size(); ++i) {
            Placed &p = list[i];
            if (i + 1 < list.size() && list[i + 1].s < p.e) {
                Placed &b = list[i + 1];
                const qint64 end = p.e, start = b.s;
                const double cutOffset = p.clip.value("transitionCutOffset").toDouble(double(end - start) / rate.fps() / 2.0);
                const qint64 lo = std::max(p.s + 1, start), hi = std::min(end, b.e - 1);
                if (lo > hi) {
                    error = QStringLiteral("Two clips on track %1 cover each other.").arg(str(track, "trackId"));
                    return;
                }
                const qint64 cut = std::clamp(start + rate.count(cutOffset), lo, hi);
                p.e = cut;
                b.src += std::llround((cut - start) * b.speed());
                b.s = cut;
                if (p.clip.value("hasTransition").toBool() && !b.clip.isEmpty()) {
                    p.blend = true;
                    p.in = cut - start;
                    p.out = end - cut;
                    const QString type = str(p.clip, "transitionType");
                    if (!audio && !type.isEmpty() && type != QLatin1String("crossfade") && type != QLatin1String("dissolve"))
                        note(QStringLiteral("Wipes become dissolves."));
                }
            }
            if (!p.clip.isEmpty()) p.gain = gainOf(p.clip, audio) * (audio ? track.value("volume").toDouble(1.0) : 1.0);
        }
        list.erase(std::remove_if(list.begin(), list.end(), [](const Placed &p) { return p.clip.isEmpty(); }), list.end());
        if (audio) {
            if (std::fabs(track.value("pan").toDouble()) > 1e-6) note(QStringLiteral("Track pan is left out."));
            audios << list;
        } else {
            videos.prepend(list);
        }
    }
    if (videos.isEmpty()) videos.append(QVector<Placed>());
    if (!state.value("timelineGrade").toArray().isEmpty()) note(QStringLiteral("The grade of the whole timeline is left out."));
    if (std::fabs(state.value("masterVolume").toDouble(1.0) - 1.0) > 1e-6) note(QStringLiteral("The master volume is left out."));

    // --- a picture and its linked sound, cut alike on tracks of the same number, become one element;
    //     the neighbours across a dissolve must do the same
    for (int t = 0; t < std::min(videos.size(), audios.size()); ++t) {
        QVector<Placed> &vs = videos[t], &as = audios[t];
        QHash<QString, int> byClip;
        for (int i = 0; i < as.size(); ++i) byClip.insert(str(as[i].clip, "clipId"), i);
        for (Placed &v : vs) {
            const int i = byClip.value(str(v.clip, "linkedClipId"), -1);
            if (i < 0) continue;
            const Placed &a = as[i];
            if (a.s == v.s && a.e == v.e && a.src == v.src && a.speed() == v.speed() && a.off == v.off && a.blend == v.blend && a.in == v.in && a.out == v.out
                && str(a.clip, "itemPath") == str(v.clip, "itemPath") && str(a.clip, "timelineRef") == str(v.clip, "timelineRef"))
                v.partner = i;
        }
        for (bool changed = true; changed;) {
            changed = false;
            const auto part = [&changed](Placed &p) { p.partner = -1; changed = true; };
            QSet<int> used;
            for (const Placed &v : vs) if (v.partner >= 0) used.insert(v.partner);
            for (int i = 0; i < vs.size(); ++i) {
                Placed &v = vs[i];
                const bool blends = v.blend && i + 1 < vs.size();
                if (blends && v.partner >= 0 && vs[i + 1].partner != v.partner + 1) part(v);
                if (blends && v.partner < 0 && vs[i + 1].partner >= 0) part(vs[i + 1]);
                // a sound that fades in from one that is not written with its picture
                if (v.partner > 0 && as[v.partner - 1].blend && !used.contains(v.partner - 1)) part(v);
            }
        }
        for (const Placed &v : vs) if (v.partner >= 0) as[v.partner].taken = true;
    }

    // --- elements
    const auto element = [&](const Placed &p, bool audio) -> NodeP {
        const QString inner = str(p.clip, "clipKind") == QLatin1String("timeline") ? str(p.clip, "timelineRef") : QString();
        const QString path = str(p.clip, "itemPath");
        NodeP n;
        Time origin;
        if (!inner.isEmpty()) {
            const QString r = compound(inner, within);
            n = make("ref-clip");
            n->set("ref", r);
        } else {
            const QString r = asset(path, fmt, audio && !isSound(path));
            const bool still = isImage(path);
            // picture only: DaVinci Resolve adds the sound of an asset-clip in spite of srcEnable="video"
            n = make(still || (!audio && p.partner < 0) ? "video" : "asset-clip");
            n->set("ref", r);
            origin = still ? Time(3600) : starts.value(plainLocalPath(path));     // a still has no time of its own
        }
        // With another speed the clip's own time is the retimed one; timeMap: that time -> the time of the media.
        // The clip begins on a whole frame, so the map may begin a part of a frame after the media's origin.
        qint64 at = p.src;
        if (const double speed = p.speed(); speed != 1.0) {
            const qint64 S = std::llround(speed * 10000);
            const auto slowed = [&](qint64 f) { return Time(f * 10000, S * rate.num) .scaled(rate.den); };
            at = qint64(std::ceil(p.src * 10000.0 / S - 1e-9));
            const Time head = origin + rate.frames(at) + slowed(-p.src);
            const double known = inner.isEmpty() ? media.value(path).toObject().value("duration").toDouble() : 0.0;
            const qint64 len = std::max(rate.count(known), p.src + qint64(std::ceil((p.e - p.s + p.out) * speed)));
            Node &map = *n->add("timeMap");
            map.add("timept")->set("time", head.text()).set("value", origin.text()).set("interp", "linear");
            map.add("timept")->set("time", (head + slowed(len)).text()).set("value", (origin + rate.frames(len)).text()).set("interp", "linear");
        }
        QString name = str(p.clip, "itemName");
        if (audio && name.endsWith(QLatin1String(" (Audio)"))) name.chop(8);      // our own mark
        n->set("name", name).set("start", (origin + rate.frames(at)).text()).set("duration", rate.frames(p.e - p.s).text());
        if (p.off) n->set("enabled", "0");
        if (n->name != QLatin1String("video") && p.partner < 0) n->set("srcEnable", audio ? "audio" : "video");
        if (!audio) place(*n, p.clip, width, height);
        return n;
    };
    const auto volume = [](Node &n, double gain) { if (std::fabs(gain - 1.0) > 1e-6) n.add("adjust-volume")->set("amount", decibel(gain)); };

    Node &seq = *parent.add("sequence");
    qint64 end = 0;
    for (const auto *tracks : {&videos, &audios})
        for (const auto &list : *tracks)
            for (const Placed &p : list) end = std::max(end, p.e);
    seq.set("format", fmt).set("duration", rate.frames(end).text()).set("tcStart", "0s").set("tcFormat", "NDF");
    Node &spine = *seq.add("spine");

    // the primary storyline: where the others are connected
    struct Base { NodeP n; qint64 s, e; Time start; };
    QVector<Base> bases;
    qint64 cursor = 0;
    const auto gap = [&](qint64 to) {
        if (to <= cursor) return;
        NodeP g = make("gap");
        g->set("name", "Gap").set("offset", rate.frames(cursor).text()).set("start", "0s").set("duration", rate.frames(to - cursor).text());
        spine.children << g;
        bases << Base{g, cursor, to, Time()};
        cursor = to;
    };
    for (const Placed &p : videos[0]) {
        gap(p.s);
        NodeP n = element(p, false);
        if (!error.isEmpty()) return;
        n->set("offset", rate.frames(p.s).text());
        if (p.partner >= 0) volume(*n, audios[0][p.partner].gain);
        spine.children << n;
        const QStringList st = n->get("start").chopped(1).split(QLatin1Char('/'));
        bases << Base{n, p.s, p.e, Time(st[0].toLongLong(), st.size() > 1 ? st[1].toLongLong() : 1)};
        cursor = p.e;
        if (p.blend) spine.children << blend(rate.frames(p.e - p.in), rate.frames(p.in + p.out), true, p.partner >= 0);
    }
    gap(end);

    // the other tracks: single clips, or a storyline of its own for clips joined by dissolves
    const auto connect = [&](const QVector<Placed> &list, int lane, bool audio, const QVector<Placed> *sounds) {
        for (int i = 0; i < list.size(); ++i) {
            if (list[i].taken) continue;
            int last = i;
            while (list[last].blend && last + 1 < list.size()) ++last;
            const Base *b = nullptr;
            for (const Base &x : bases) if (list[i].s >= x.s && list[i].s < x.e) b = &x;
            if (!b) return;                       // cannot be: the gap at the end covers everything
            const QString at = (b->start + rate.frames(list[i].s - b->s)).text();
            const NodeP storyline = last > i ? make("spine") : NodeP();
            for (int k = i; k <= last; ++k) {
                const Placed &p = list[k];
                NodeP n = element(p, audio);
                if (!error.isEmpty()) return;
                if (audio) volume(*n, p.gain);
                else if (p.partner >= 0) volume(*n, (*sounds)[p.partner].gain);
                if (!storyline) {
                    n->set("lane", QString::number(lane)).set("offset", at);
                    b->n->children << n;
                    continue;
                }
                n->set("offset", rate.frames(p.s - list[i].s).text());
                storyline->children << n;
                if (k < last) storyline->children << blend(rate.frames(p.e - p.in - list[i].s), rate.frames(p.in + p.out), !audio, audio || p.partner >= 0);
            }
            if (storyline) {
                storyline->set("lane", QString::number(lane)).set("offset", at);
                b->n->children << storyline;
            }
            i = last;
        }
    };
    for (int t = 1; t < videos.size(); ++t) connect(videos[t], t, false, t < audios.size() ? &audios[t] : nullptr);
    for (int t = 0; t < audios.size(); ++t) connect(audios[t], -(t + 1), true, nullptr);
}

// ---- reading -------------------------------------------------------------

// "1001/30000s", "5s", "2.5s" -> seconds
double seconds(const QString &text, double def = 0.0)
{
    QString t = text.trimmed();
    if (t.endsWith(QLatin1Char('s'))) t.chop(1);
    const QStringList p = t.split(QLatin1Char('/'));
    bool a = false, b = true;
    const double n = p.value(0).toDouble(&a), d = p.size() > 1 ? p[1].toDouble(&b) : 1.0;
    const double v = a && b && d > 0.0 && p.size() <= 2 ? n / d : def;
    return std::isfinite(v) ? v : def;
}

NodeP parse(const QByteArray &xml, QString &error)
{
    QXmlStreamReader r(xml);
    NodeP root;
    QVector<NodeP> stack;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement()) {
            if (stack.size() > 256) { error = QStringLiteral("too many levels"); return {}; }
            NodeP n = std::make_shared<Node>(Node{r.name().toString(), {}, {}});
            for (const auto &a : r.attributes()) n->attrs.append({a.name().toString(), a.value().toString()});
            if (stack.isEmpty()) root = n;
            else stack.last()->children << n;
            stack << n;
        } else if (r.isEndElement()) {
            stack.removeLast();
        }
    }
    if (r.hasError()) { error = r.errorString(); return {}; }
    return root;
}

const double kUnknown = std::numeric_limits<double>::infinity();

struct InClip {
    QJsonObject o;
    bool audio = false, off = false;
    int lane = 0;                       // of a picture; a sound: of its picture, or its own
    bool own = false;                   // a sound that is not part of a picture's element
    double start = 0, dur = 0, src = 0;
    double head = 0, tail = kUnknown;   // media before / after, as long as it plays
    double speed = 1;
    int chain = -1;                     // clips joined by a dissolve stay on one track
    int track = 0;
    double w = 0, h = 0;                // size of the picture, 0 = not known
};

struct Reader {
    QString baseDir;
    QStringList notes, media;
    QHash<QString, const Node *> formats, assets, compounds, effects;
    QHash<QString, QString> keys;       // compound id -> its key in the result
    QHash<QString, double> lengths;
    QStringList within;
    QJsonArray inner;
    int chains = 0;

    void note(const QString &s) { if (!notes.contains(s)) notes << s; }
    QJsonObject timeline(const Node &sequence, const QString &name, const QJsonObject &outer);
    QString compound(const QString &ref, const QJsonObject &settings);
};

QJsonObject settingsOf(const Node *format, double &fps)
{
    QJsonObject s;
    Rate rate;
    bool known = false;
    int w = 0, h = 0;
    if (format) {
        const QStringList d = format->get("frameDuration").chopped(format->has("frameDuration") ? 1 : 0).split(QLatin1Char('/'));
        if (d.size() == 2) known = FrameRate::parse(QString::number(d[1].toDouble() / std::max(1.0, d[0].toDouble()), 'f', 3), rate.num, rate.den);
        w = format->get("width").toInt();
        h = format->get("height").toInt();
        // Apple's own names: FFVideoFormat1080p25, FFVideoFormat3840x2160p2398, FFVideoFormat1080i50
        static const QRegularExpression re(QStringLiteral("^FFVideoFormat(?:(\\d+)x)?(\\d+)([pi])(\\d+)"));
        const QRegularExpressionMatch m = re.match(format->get("name"));
        if (m.hasMatch()) {
            if (h <= 0) h = m.captured(2).toInt();
            if (w <= 0) w = m.captured(1).isEmpty() ? (h * 16 + 8) / 9 : m.captured(1).toInt();
            const QString f = m.captured(4);
            double v = f.size() == 4 ? f.toDouble() / 100.0 : f.toDouble();
            if (m.captured(3) == QLatin1String("i")) v /= 2;
            if (!known) known = FrameRate::parse(QString::number(v, 'f', 3), rate.num, rate.den);
        }
    }
    fps = known ? rate.fps() : 25.0;
    s["fps"] = rate.den == 1 ? QString::number(rate.num) : QString::number(fps, 'f', rate.den == 1001 ? 2 : 3);
    if (w > 0 && h > 0) { s["width"] = w; s["height"] = h; }
    return s;
}

struct Walk {
    Reader &r;
    double fps;
    QJsonObject settings;
    QVector<InClip> out;
    QVector<const Node *> holders;      // the clip elements around the one being read

    // Position and zoom -> our transform effect ("" = the picture just fits the frame); see Writer::place().
    QString placed(const InClip &c, const Node &n)
    {
        const Node *t = n.child("adjust-transform"), *f = n.child("adjust-conform");
        for (int i = holders.size(); i-- > 0;) {
            if (!t) t = holders[i]->child("adjust-transform");
            if (!f) f = holders[i]->child("adjust-conform");
        }
        if (!t && !f) return {};
        const auto pair = [t](const char *key, double def) {
            const QStringList v = t ? t->get(key).split(QLatin1Char(' '), Qt::SkipEmptyParts) : QStringList();
            bool a = false, b = false;
            const QPointF q(v.value(0).toDouble(&a), v.value(1).toDouble(&b));
            return a && b && std::isfinite(q.x()) && std::isfinite(q.y()) ? q : QPointF(def, def);
        };
        const QPointF pos = pair("position", 0), scale = pair("scale", 1), anchor = pair("anchor", 0);
        if (t && !t->children.isEmpty()) r.note(QStringLiteral("Position / zoom keyframes were left out."));
        if (t && std::fabs(t->get("rotation").toDouble()) > 1e-6) r.note(QStringLiteral("Rotation was left out."));
        const QString type = f ? f->get("type", "fit") : QStringLiteral("fit");
        const double W = settings.value("width").toDouble(), H = settings.value("height").toDouble();
        const bool plain = pos.isNull() && anchor.isNull() && scale == QPointF(1, 1) && type == QLatin1String("fit");
        if (plain) return {};
        if (W <= 0 || H <= 0 || c.w <= 0 || c.h <= 0 || scale.x() <= 0 || scale.y() <= 0) {
            r.note(QStringLiteral("Position / zoom was left out where it cannot be shown here (mirrored, or the size of the picture is not in the file)."));
            return {};
        }
        const QSizeF base = conformed(c.w, c.h, W, H, type), fit = conformed(c.w, c.h, W, H, "fit");
        const double w = base.width() * scale.x(), h = base.height() * scale.y();
        const double x = W / 2 + (pos.x() - anchor.x() * scale.x()) / 100 * H - w / 2, y = H / 2 - (pos.y() - anchor.y() * scale.y()) / 100 * H - h / 2;
        if (std::fabs(w - fit.width()) < 0.05 && std::fabs(h - fit.height()) < 0.05 && std::fabs(x - (W - w) / 2) < 0.05 && std::fabs(y - (H - h) / 2) < 0.05) return {};
        const auto r2 = [](double v) { return std::round(v * 100) / 100; };
        return QString::fromUtf8(QJsonDocument(QJsonArray{QJsonObject{{"id", newId("fx_")}, {"type", "transform"}, {"enabled", true},
            {"params", QJsonObject{{"fposx", r2(x)}, {"fposy", r2(y)}, {"fwidth", r2(w)}, {"fheight", r2(h)}}}}}).toJson(QJsonDocument::Compact));
    }

    // The speed of a timeMap, which begins at the point from -> to. A changing one: its average.
    double speedOf(const Node &n, double &from, double &to)
    {
        QVector<QPair<double, double>> p;
        for (const auto &x : n.child("timeMap")->children)
            if (x->name == QLatin1String("timept")) p.append({seconds(x->get("time")), seconds(x->get("value"))});
        const double t = p.isEmpty() ? 0.0 : p.last().first - p.first().first;
        const double v = t > 1e-6 ? (p.last().second - p.first().second) / t : 0.0;
        if (v < 0.1 - 1e-6 || v > 10.0 + 1e-6) {
            r.note(QStringLiteral("A clip plays at normal speed: only 10% - 1000% forwards is supported (no frozen or reversed pictures)."));
            return 1.0;
        }
        for (const auto &q : p)
            if (std::fabs(p.first().second + (q.first - p.first().first) * v - q.second) > 0.5 / fps) {
                r.note(QStringLiteral("Changing speeds are not supported: such a clip plays at its average speed."));
                break;
            }
        from = p.first().first;
        to = p.first().second;
        return std::round(v * 1e4) / 1e4;
    }

    double snap(double s) const { return std::round(s * fps) / fps; }

    void add(InClip c, const Node &n, const QString &path, const QString &innerKey, double lo, double hi)
    {
        // inside a container only what its window shows
        const double cutHead = std::max(0.0, lo - c.start), end = std::min(hi, c.start + c.dur);
        c.start += cutHead;
        c.src += cutHead * c.speed;
        c.dur = snap(end) - snap(c.start);
        c.start = snap(c.start);
        if (c.dur < 0.5 / fps) return;
        c.src = std::max(0.0, c.src);
        c.head = isImage(path) ? kUnknown : c.src / c.speed;
        c.o = {{"hasTransition", false}, {"transitionDuration", 0}, {"transitionType", ""}, {"transitionCutOffset", 0}, {"transitionOriginalBId", ""},
               {"transitionOriginalStartB", 0}, {"transitionAudioTrimA", 0}, {"linkGroupId", ""}, {"linkedClipId", ""}, {"isLinked", false},
               {"sourceItemId", ""}, {"waveformPath", ""}, {"effects", ""}, {"clipKind", ""}, {"titleParams", ""}, {"itemPath", path},
               {"clipId", newId("clip_")}, {"hasVideo", !c.audio}, {"hasAudio", c.audio},
               {"itemName", n.get("name").isEmpty() ? QFileInfo(path).fileName() : n.get("name")}};
        if (std::fabs(c.speed - 1.0) > 1e-6 && !isImage(path)) c.o["speed"] = c.speed;
        if (!innerKey.isEmpty()) {
            c.o["clipKind"] = "timeline";
            c.o["timelineRef"] = innerKey;
            c.o["nestedLength"] = r.lengths.value(innerKey);
            c.w = settings.value("width").toDouble();
            c.h = settings.value("height").toDouble();
        }
        if (!c.audio) c.o["effects"] = placed(c, n);
        if (const Node *v = n.child("adjust-volume"); v && c.audio) {
            QString amount = v->get("amount", "0dB").trimmed();
            if (amount.endsWith(QLatin1String("dB"), Qt::CaseInsensitive)) amount.chop(2);
            bool ok = false;
            const double db = amount.toDouble(&ok);
            if (!v->children.isEmpty()) r.note(QStringLiteral("Volume keyframes were left out."));
            if (ok && std::fabs(db) > 0.004)
                c.o["effects"] = QString::fromUtf8(QJsonDocument(QJsonArray{QJsonObject{
                    {"id", newId("fx_")}, {"type", "volume"}, {"name", "volume"}, {"enabled", true},
                    {"params", QJsonObject{{"volume", db <= -95.9 ? 0.0 : std::min(10.0, std::pow(10.0, db / 20.0))}}}}}).toJson(QJsonDocument::Compact));
        }
        if (!path.isEmpty() && !r.media.contains(path)) r.media << path;
        out << c;
    }

    // An element whose first frame is at `at` (seconds of the timeline), cut to lo..hi.
    // carried: the lane of the element that contains it; a sound in there belongs to that picture.
    void element(const Node &n, double at, int lane, bool off, double lo, double hi, bool contained, int depth)
    {
        if (depth > kMaxDepth) return;
        off = off || n.get("enabled", "1") == QLatin1String("0");
        const QString &kind = n.name;
        double start = seconds(n.get("start")), dur = seconds(n.get("duration"));
        const QString which = n.get("srcEnable", "all");
        const bool video = which != QLatin1String("audio"), audio = which != QLatin1String("video");
        InClip c;
        c.start = at;
        c.lane = lane;
        c.off = off;
        const bool retimed = n.child("timeMap") && kind != QLatin1String("clip") && kind != QLatin1String("sync-clip");
        double from = 0.0, to = 0.0;                    // the map: this time of the clip is this time of the media
        if (retimed) c.speed = speedOf(n, from, to);
        else if (n.child("timeMap")) r.note(QStringLiteral("The speed of a clip with several things in it is not supported: it plays at normal speed."));
        const auto inMedia = [&](double t) { return retimed && (from != 0.0 || to != 0.0 || c.speed != 1.0) ? to + (t - from) * c.speed : t; };
        for (const auto &x : n.children)
            if (x->name.startsWith(QLatin1String("filter-")) || (x->name.startsWith(QLatin1String("adjust-")) && x->name != QLatin1String("adjust-volume")
                                                                 && x->name != QLatin1String("adjust-transform") && x->name != QLatin1String("adjust-conform")))
                r.note(QStringLiteral("Effects and colours of other programs were left out."));

        const bool plain = kind == QLatin1String("video") || kind == QLatin1String("audio");
        if (kind == QLatin1String("asset-clip") || plain) {
            const Node *a = r.assets.value(n.get("ref"));
            if (!a) {
                if (!n.get("ref").isEmpty()) r.note(QStringLiteral("Titles, generators and clips without a media file became empty places."));
            } else {
                const Node *rep = nullptr;
                for (const auto &m : a->children)
                    if (m->name == QLatin1String("media-rep") && (!rep || m->get("kind", "original-media") == QLatin1String("original-media"))) rep = m.get();
                const QString path = mediaPathOf(rep ? rep->get("src") : a->get("src"), r.baseDir);
                const double origin = seconds(a->get("start")), length = seconds(a->get("duration"));
                if (!n.has("start") && !plain) start = origin;
                if (dur <= 0.0) dur = length;
                const bool said = a->has("hasVideo") || a->has("hasAudio");
                const bool hasV = said ? a->get("hasVideo") == QLatin1String("1") : !isSound(path);
                const bool hasA = said ? a->get("hasAudio") == QLatin1String("1") : !isImage(path);
                c.dur = dur;
                c.src = isImage(path) ? 0.0 : inMedia(start) - origin;
                const auto tail = [&](double src, double d) { return length > 0.0 && !isImage(path) ? std::max(0.0, (length - src) / c.speed - d) : kUnknown; };
                c.tail = tail(c.src, dur);
                double unused = 0;
                const QJsonObject size = settingsOf(r.formats.value(a->get("format")), unused);
                c.w = size.value("width").toDouble();
                c.h = size.value("height").toDouble();
                if (path.isEmpty()) r.note(QStringLiteral("Titles, generators and clips without a media file became empty places."));
                else {
                    if (hasV && video && kind != QLatin1String("audio")) add(c, n, path, {}, lo, hi);
                    if (hasA && audio && kind != QLatin1String("video")) {
                        c.audio = true;
                        // a lone sound has its own lane; one in a container goes with the picture there
                        c.own = !contained && (!hasV || !video || kind == QLatin1String("audio"));
                        if (n.has("audioStart") || n.has("audioDuration")) {     // the sound is cut elsewhere (J / L cut)
                            const double s = seconds(n.get("audioStart"), start);
                            c.start = at + s - start;
                            c.src = inMedia(s) - origin;
                            c.dur = seconds(n.get("audioDuration"), dur);
                            c.tail = tail(c.src, c.dur);
                        }
                        add(c, n, path, {}, contained ? lo : -kUnknown, contained ? hi : kUnknown);
                    }
                }
            }
        } else if (kind == QLatin1String("ref-clip")) {
            const QString key = r.compound(n.get("ref"), settings);
            if (key.isEmpty()) r.note(QStringLiteral("\"%1\" could not be read: an empty place.").arg(n.get("name")));
            else {
                const Node *seq = r.compounds.value(n.get("ref"))->child("sequence");
                const double origin = seconds(seq->get("tcStart"));
                if (!n.has("start")) start = origin;
                c.src = inMedia(start) - origin;
                c.dur = dur;
                c.tail = std::max(0.0, (r.lengths.value(key) - c.src) / c.speed - dur);
                bool hasV = false, hasA = false;
                for (const QJsonValue &t : r.inner)
                    if (str(t.toObject(), "key") == key)
                        for (const QJsonValue &x : t.toObject().value("state").toObject().value("clips").toArray()) {
                            hasV = hasV || x.toObject().value("hasVideo").toBool();
                            hasA = hasA || x.toObject().value("hasAudio").toBool();
                        }
                if (hasV && video) add(c, n, {}, key, lo, hi);
                if (hasA && audio) { c.audio = true; c.own = !contained && !(hasV && video); add(c, n, {}, key, lo, hi); }
            }
        } else if (kind == QLatin1String("clip") || kind == QLatin1String("sync-clip")) {
            // what it contains, as far as its own range shows it
            const double a = std::max(lo, at), b = std::min(hi, at + dur);
            holders << &n;
            for (const auto &x : n.children) {
                if (x->has("lane") && x->get("lane") != QLatin1String("0") && x->name != QLatin1String("audio")) continue;      // connected: below
                if (x->name == QLatin1String("spine")) spine(*x, at - start, lane, off, a, b, true, depth + 1);
                else if (isStory(x->name)) element(*x, at - start + seconds(x->get("offset")), lane, off, a, b, true, depth + 1);
            }
            holders.removeLast();
        } else if (kind == QLatin1String("audition")) {
            for (const auto &x : n.children)
                if (isStory(x->name)) { element(*x, at, lane, off, lo, hi, contained, depth + 1); break; }
            return;
        } else if (kind == QLatin1String("title") || kind == QLatin1String("caption")) {
            r.note(QStringLiteral("Titles, generators and clips without a media file became empty places."));
        } else if (kind == QLatin1String("mc-clip")) {
            r.note(QStringLiteral("Multicam clips are not supported: an empty place."));
        }

        // what is connected to it; its offsets count in this element's own time
        for (const auto &x : n.children) {
            const int l = x->get("lane").toInt();
            const bool inClip = kind == QLatin1String("clip") || kind == QLatin1String("sync-clip");
            if (l == 0 || (inClip && x->name == QLatin1String("audio"))) continue;
            const double t = at + seconds(x->get("offset"), start) - start;
            if (x->name == QLatin1String("spine")) spine(*x, t, lane + l, off && contained, -kUnknown, kUnknown, false, depth + 1);
            else if (isStory(x->name)) {
                // a video element carries its own sound this way
                const bool sound = plain && x->name == QLatin1String("audio") && contained;
                element(*x, t, sound ? lane : lane + l, off && contained, sound ? lo : -kUnknown, sound ? hi : kUnknown, sound, depth + 1);
            }
        }
    }

    static bool isStory(const QString &name)
    {
        static const QStringList kinds{"asset-clip", "ref-clip", "clip", "sync-clip", "mc-clip", "video", "audio", "title", "caption", "gap", "audition"};
        return kinds.contains(name);
    }

    // Elements one after the other; `at`: where offset 0 of the spine is.
    void spine(const Node &n, double at, int lane, bool off, double lo, double hi, bool contained, int depth)
    {
        if (depth > kMaxDepth) return;
        double cursor = at;
        int from = -1, to = -1;                // the clips of the element before, in out
        const Node *pending = nullptr;
        for (const auto &x : n.children) {
            if (x->name == QLatin1String("transition")) {
                if (from >= 0 && to > from) pending = x.get();
                else r.note(QStringLiteral("A fade from an empty place was left out."));
                continue;
            }
            if (!isStory(x->name)) continue;
            double t = x->has("offset") ? at + seconds(x->get("offset")) : cursor;
            const double over = pending ? seconds(pending->get("duration")) : 0.0;
            const bool overlap = pending && !pending->has("offset") && !x->has("offset");      // as the DTD tells it: the two lie over each other
            if (overlap) t = cursor - over;
            const int first = out.size();
            element(*x, t, lane, off, lo, hi, contained, depth);
            double dur = seconds(x->get("duration"));
            if (dur <= 0.0 && r.assets.contains(x->get("ref"))) dur = seconds(r.assets.value(x->get("ref"))->get("duration"));
            // only what this element itself showed: the connected ones come after its own two
            int last = first;
            while (last < out.size() && last < first + 2 && !out[last].own && out[last].lane == lane) ++last;
            if (last == first && first < out.size() && out[first].lane == lane) last = first + 1;
            if (pending) {
                bool done = false;
                const bool v = pending->child("filter-video"), a = pending->child("filter-audio"), both = !v && !a;
                for (int i = from; i < to; ++i)
                    for (int k = first; k < last; ++k)
                        if (out[i].audio == out[k].audio && (both || (out[i].audio ? a : v)))
                            done = blend(out[i], out[k], *pending, t, at, overlap ? over : 0.0) || done;
                if (first == last) r.note(QStringLiteral("A fade to an empty place was left out."));
                else if (!done) r.note(QStringLiteral("A transition without spare media at the cut was left out."));
                if (v) {
                    const Node *e = r.effects.value(pending->child("filter-video")->get("ref"));
                    const QString name = e ? e->get("name") : pending->get("name");
                    if (!name.isEmpty() && !name.contains(QLatin1String("Dissolve"), Qt::CaseInsensitive)) r.note(QStringLiteral("Transitions of other programs became dissolves."));
                }
            }
            pending = nullptr;
            from = first;
            to = last;
            cursor = t + dur;
        }
        if (pending) r.note(QStringLiteral("A fade to an empty place was left out."));
    }

    // The dissolve between two clips that meet at `cut`: both reach into media they do not show.
    bool blend(InClip &a, InClip &b, const Node &t, double cut, double at, double overlap)
    {
        double i = 0.0, o = 0.0, middle = 0.0;
        if (overlap > 0.0) {
            i = snap(overlap);
            middle = i / 2;
        } else {
            if (std::fabs(a.start + a.dur - b.start) > 0.5 / fps) return false;
            const double from = at + seconds(t.get("offset")), dur = seconds(t.get("duration"));
            const auto frames = [this](double x) { return std::max(0.0, std::floor(x * fps + 1e-4) / fps); };
            i = frames(std::min({cut - from, b.head, a.dur - 1.0 / fps}));
            o = frames(std::min({from + dur - cut, a.tail, b.dur - 1.0 / fps}));
            middle = i;
            a.dur += o;
            a.tail -= o;
            b.start -= i;
            b.src -= i * b.speed;
            b.dur += i;
            b.head -= i;
        }
        if (i + o < 0.5 / fps) return false;
        a.o["hasTransition"] = true;
        a.o["transitionDuration"] = i + o;
        a.o["transitionCutOffset"] = middle;
        a.o["transitionType"] = "crossfade";
        a.o["transitionOriginalBId"] = b.o["clipId"];
        a.o["transitionOriginalStartB"] = b.start + i;
        if (a.chain < 0) a.chain = ++r.chains;
        b.chain = a.chain;
        return true;
    }
};

QJsonObject Reader::timeline(const Node &sequence, const QString &name, const QJsonObject &outer)
{
    double fps = 25.0;
    QJsonObject settings = settingsOf(formats.value(sequence.get("format")), fps);
    if (!outer.isEmpty()) {              // one inside another has the size and rate of that one
        if (settings != outer) note(QStringLiteral("\"%1\" has another size or frame rate than the timeline it is in: it takes over that one's.").arg(name));
        settings = outer;
        Rate rate;
        if (FrameRate::parse(str(outer, "fps"), rate.num, rate.den)) fps = rate.fps();
    }
    Walk w{*this, fps, settings, {}};
    if (const Node *s = sequence.child("spine")) {
        // offsets count from the sequence's first timecode, if it has one
        double first = seconds(sequence.get("tcStart"));
        for (const auto &x : s->children)
            if (x->has("offset") && x->name != QLatin1String("transition")) { if (seconds(x->get("offset")) + 0.5 / fps < first) first = 0.0; break; }
        w.spine(*s, -first, 0, false, -kUnknown, kUnknown, false, 0);
    }

    // --- tracks. Pictures: by lane. Sounds: with their picture's track, or by their own lane.
    int low = 0;
    for (const InClip &c : w.out) if (!c.audio) low = std::min(low, c.lane);
    QMap<int, QVector<QPair<double, double>>> busy[2];
    QHash<int, int> chainTrack;
    const auto fits = [&](bool audio, int track, const InClip &c) {
        for (const auto &b : busy[audio].value(track))
            if (c.start < b.second - 0.25 / fps && b.first < c.start + c.dur - 0.25 / fps) return false;
        return true;
    };
    QHash<int, QVector<int>> chain;
    for (int i = 0; i < w.out.size(); ++i) if (w.out[i].chain >= 0) chain[w.out[i].chain] << i;
    for (int i = 0; i < w.out.size(); ++i) {
        InClip &c = w.out[i];
        if (c.track > 0) continue;
        int t = !c.audio ? c.lane - low + 1 : !c.own ? std::max(0, c.lane - low) + 1 : c.lane == 0 ? 1 : std::abs(c.lane);
        t = std::min(t, 99);
        const QVector<int> together = c.chain >= 0 ? chain.value(c.chain) : QVector<int>{i};
        while (!std::all_of(together.begin(), together.end(), [&](int k) { return fits(c.audio, t, w.out[k]); })) ++t;
        for (int k : together) w.out[k].track = t;
        for (int k : together) busy[c.audio][t].append({w.out[k].start, w.out[k].start + w.out[k].dur});
    }

    // --- switched-off clips: a whole track of them is a hidden / muted one
    QMap<int, bool> on[2];
    for (const InClip &c : w.out) on[c.audio][c.track] = on[c.audio].value(c.track) || !c.off;
    QVector<InClip> clips;
    for (const InClip &c : w.out) {
        if (c.off && on[c.audio].value(c.track)) note(QStringLiteral("Clips that are switched off were left out."));
        else clips << c;
    }
    QSet<QString> here;
    for (const InClip &c : clips) here.insert(str(c.o, "clipId"));
    for (InClip &c : clips)
        if (c.o.value("hasTransition").toBool() && !here.contains(str(c.o, "transitionOriginalBId"))) {
            c.o["hasTransition"] = false;
            c.o["transitionOriginalBId"] = "";
        }

    // --- a picture and a sound of the same thing at the same place are linked
    const auto place = [fps](const InClip &c) {
        return str(c.o, "itemPath") + str(c.o, "timelineRef") + QStringLiteral("|%1|%2|%3").arg(std::llround(c.start * fps))
            .arg(std::llround((c.start + c.dur) * fps)).arg(std::llround(c.src * fps));
    };
    QHash<QString, QVector<int>> sounds;
    for (int i = 0; i < clips.size(); ++i) if (clips[i].audio) sounds[place(clips[i])] << i;
    for (int i = 0; i < clips.size(); ++i) {
        if (clips[i].audio) continue;
        auto it = sounds.find(place(clips[i]));
        if (it == sounds.end() || it->isEmpty()) continue;
        // the one on the track of the same number, if there is a choice
        int k = 0;
        for (int j = 0; j < it->size(); ++j) if (clips[it->at(j)].track == clips[i].track) k = j;
        const int a = it->takeAt(k);
        const QString g = newId("grp_");
        for (const auto &p : {std::pair<int, int>(i, a), std::pair<int, int>(a, i)}) {
            clips[p.first].o["linkGroupId"] = g;
            clips[p.first].o["linkedClipId"] = clips[p.second].o["clipId"];
            clips[p.first].o["isLinked"] = true;
        }
        clips[i].o["hasAudio"] = true;             // its file has sound
    }

    QJsonArray tracks, arr;
    const auto track = [&](bool audio, int t) {
        tracks << QJsonObject{{"trackId", (audio ? QStringLiteral("A%1") : QStringLiteral("V%1")).arg(t)}, {"type", audio ? "audio" : "video"}, {"name", ""},
                              {"disabled", false}, {"hidden", !audio && !on[0].value(t, true)}, {"muted", audio && !on[1].value(t, true)},
                              {"volume", 1.0}, {"solo", false}, {"pan", 0.0}, {"locked", false}};
    };
    for (int t = on[0].isEmpty() ? 1 : on[0].lastKey(); t >= 1; --t) track(false, t);
    for (int t = 1, n = on[1].isEmpty() ? 1 : on[1].lastKey(); t <= n; ++t) track(true, t);
    double total = 0.0;
    std::stable_sort(clips.begin(), clips.end(), [](const InClip &a, const InClip &b) { return a.start < b.start; });
    for (InClip &c : clips) {
        c.o["trackId"] = (c.audio ? QStringLiteral("A%1") : QStringLiteral("V%1")).arg(c.track);
        c.o["startTime"] = c.start;
        c.o["durationSeconds"] = c.dur;
        c.o["sourceOffset"] = c.src;
        c.o["xPos"] = c.start * 50.0;
        total = std::max(total, c.start + c.dur);
        arr << c.o;
    }
    return {{"name", name}, {"comment", ""}, {"settings", settings}, {"length", total},
            {"state", QJsonObject{{"tracks", tracks}, {"clips", arr}, {"pixelsPerSecond", 50}, {"totalSeconds", std::max(120.0, total)},
                                  {"masterVolume", 1.0}, {"rippleAllTracks", false}}}};
}

// A compound clip -> the key of its timeline, read once however often it is used. "" = none.
QString Reader::compound(const QString &ref, const QJsonObject &settings)
{
    if (keys.contains(ref)) return keys.value(ref);
    const Node *m = compounds.value(ref), *seq = m ? m->child("sequence") : nullptr;
    if (!seq || within.contains(ref) || within.size() >= kMaxDepth) return {};
    within << ref;
    QJsonObject t = timeline(*seq, m->get("name", "Compound clip"), settings);
    within.removeLast();
    const double length = t.take("length").toDouble();
    if (length <= 0.0) return {};
    const QString key = QStringLiteral("inner%1").arg(inner.size());
    t["key"] = key;
    t["inner"] = true;
    inner << t;
    keys.insert(ref, key);
    lengths.insert(key, length);
    return key;
}

} // namespace

QJsonObject FcpxmlFormat::write(const QJsonArray &timelines, const QJsonObject &media, const QString &projectName, double defaultFps)
{
    Writer w;
    w.media = media;
    QJsonArray list;
    for (const QJsonValue &v : timelines) {
        QJsonObject t = v.toObject(), s = t.value("settings").toObject();
        int num = 0, den = 1;
        if (!FrameRate::parse(s.value("fps").toVariant().toString(), num, den)) s["fps"] = QString::number(defaultFps, 'f', 3);
        t["settings"] = s;
        w.byId.insert(str(t, "id"), t);
        list << t;
    }
    NodeP event = make("event");
    event->set("name", projectName.isEmpty() ? QStringLiteral("GPU Cine Studio") : projectName);
    for (const QJsonValue &v : list) {
        const QJsonObject t = v.toObject();
        if (t.value("inner").toBool()) continue;
        Node &p = *event->add("project");
        p.set("name", str(t, "name"));
        w.sequence(p, t, {str(t, "id")});
        if (!w.error.isEmpty()) return {{"ok", false}, {"error", w.error}};
    }
    if (event->children.isEmpty()) return {{"ok", false}, {"error", "No timeline to export."}};

    QString xml;
    QXmlStreamWriter x(&xml);
    x.setAutoFormatting(true);
    x.writeStartDocument();
    x.writeDTD(QStringLiteral("<!DOCTYPE fcpxml>"));
    x.writeStartElement("fcpxml");
    x.writeAttribute("version", "1.9");
    put(x, *w.resources);
    x.writeStartElement("library");      // optional in the DTD, DaVinci Resolve refuses a file without it
    put(x, *event);
    x.writeEndElement();
    x.writeEndDocument();
    return {{"ok", true}, {"xml", xml}, {"notes", QJsonArray::fromStringList(w.notes)}};
}

QJsonObject FcpxmlFormat::read(const QByteArray &xml, const QString &baseDir)
{
    const auto fail = [](const QString &why) { return QJsonObject{{"ok", false}, {"error", why}}; };
    QString error;
    const NodeP root = parse(xml, error);
    if (!root) return fail(QStringLiteral("The file is damaged or not an XML file (%1).").arg(error));
    if (root->name == QLatin1String("xmeml"))
        return fail(QStringLiteral("This is the older Final Cut Pro 7 XML; only FCPXML (Final Cut Pro X and later) can be read."));
    if (root->name != QLatin1String("fcpxml")) return fail(QStringLiteral("This is not an FCPXML file."));
    if (!root->get("version").startsWith(QLatin1String("1."))) return fail(QStringLiteral("FCPXML version \"%1\" is not known.").arg(root->get("version")));

    Reader r;
    r.baseDir = baseDir;
    if (const Node *res = root->child("resources"))
        for (const auto &n : res->children) {
            const QString id = n->get("id");
            if (n->name == QLatin1String("format")) r.formats.insert(id, n.get());
            else if (n->name == QLatin1String("asset")) r.assets.insert(id, n.get());
            else if (n->name == QLatin1String("media")) r.compounds.insert(id, n.get());
            else if (n->name == QLatin1String("effect")) r.effects.insert(id, n.get());
        }
    QVector<const Node *> projects;
    const std::function<void(const Node &)> find = [&](const Node &n) {
        for (const auto &c : n.children) {
            if (c->name == QLatin1String("project")) projects << c.get();
            else if (c->name == QLatin1String("library") || c->name == QLatin1String("event")) find(*c);
        }
    };
    find(*root);
    if (projects.isEmpty() && root->child("resources"))          // only compound clips: these are the timelines
        for (const auto &n : root->child("resources")->children)
            if (n->name == QLatin1String("media") && n->child("sequence")) projects << n.get();
    QJsonArray timelines;
    for (const Node *p : projects) {
        const Node *seq = p->child("sequence");
        if (!seq) continue;
        QJsonObject t = r.timeline(*seq, p->get("name"), {});
        t.remove("length");
        t["key"] = QStringLiteral("t%1").arg(timelines.size());
        t["inner"] = false;
        timelines << t;
    }
    if (timelines.isEmpty()) return fail(QStringLiteral("There is no timeline (project) in this file."));
    for (const QJsonValue &t : r.inner) timelines << t;
    return {{"ok", true}, {"timelines", timelines}, {"media", QJsonArray::fromStringList(r.media)}, {"notes", QJsonArray::fromStringList(r.notes)}};
}
